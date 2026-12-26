/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * n3_dxgi_nvenc.cpp — Native zero-copy Windows DXGI Desktop Duplication ->
 * D3D11 VideoProcessor (GPU scale) -> NVENC H.264 ULL -> TCP [u32 LE len][AU]
 * sender for OpenN3Display / DJI Goggles N3.
 *
 * Eliminates FFmpeg's CPU readback (hwdownload/hwupload_cuda) and stdout pipe,
 * keeping frames 100% on the NVIDIA GPU from desktop capture to H.264 bitstream.
 *
 * Link behaviour (see device/video0-rx/v0_link.h for the shared wire protocol):
 *   - encode rate capped at --max-fps (default: --fps), newest capture wins;
 *   - infinite GOP with IDR on connect and on receiver request ('N3I?' back-channel);
 *     receivers without a back-channel keep the periodic --gop IDR cadence;
 *   - never sends an AU above V0_MAX_AU_BYTES: it is skipped and the next frame
 *     is a forced IDR at a raised QP floor (v0_oversize_t);
 *   - reconnects for up to --reconnect-sec after a send failure or peer close;
 *   - retries a lost desktop duplication for up to --access-lost-sec while
 *     re-sending the last frame so the receiver's dead-link timer never fires.
 *
 * NVENC: speaks the lower of this header's API (13.1) and the driver's maximum,
 * down to 12.2 (nvenc_api_ver.h), so R580 drivers for GTX 900/1000 and Quadro
 * M/P GPUs (API 13.0) work too. --nvenc-api X.Y caps it for testing.
 *
 * License: GPL-3.0-or-later, see LICENSE; linking permission in THIRD_PARTY_NOTICES.md 1.1.
 */

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_5.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "nvEncodeAPI.h"
#include "nvenc_api_ver.h"
#include "../../device/video0-rx/v0_link.h"

#define N3_SENDER_VERSION "0.4.2"

// Re-stamping with the header's own API must give back every *_VER macro unchanged.
static_assert(n3_nvenc_api(NVENCAPI_MAJOR_VERSION, NVENCAPI_MINOR_VERSION) == NVENCAPI_VERSION, "API bits");
static_assert(n3_nvenc_restamp(NV_ENC_CONFIG_VER, NVENCAPI_VERSION) == NV_ENC_CONFIG_VER, "restamp");
static_assert(n3_nvenc_restamp(NV_ENC_PIC_PARAMS_VER, NVENCAPI_VERSION) == NV_ENC_PIC_PARAMS_VER, "restamp");
static_assert(n3_nvenc_restamp(NV_ENC_LOCK_BITSTREAM_VER, NVENCAPI_VERSION) == NV_ENC_LOCK_BITSTREAM_VER, "restamp");
// The struct revisions nvenc_api_ver.h was checked against (12.2 .. 13.1). A newer
// nvEncodeAPI.h that changes one of them must be checked again before it builds.
static_assert(((NV_ENCODE_API_FUNCTION_LIST_VER >> 16) & 0xFF) == 2, "FUNCTION_LIST revision");
static_assert(((NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER >> 16) & 0xFF) == 1, "OPEN_ENCODE_SESSION_EX revision");
static_assert(((NV_ENC_PRESET_CONFIG_VER >> 16) & 0xFF) == 5, "PRESET_CONFIG revision");
static_assert(((NV_ENC_CONFIG_VER >> 16) & 0xFF) == 9, "CONFIG revision");
static_assert(((NV_ENC_INITIALIZE_PARAMS_VER >> 16) & 0xFF) == 7, "INITIALIZE_PARAMS revision");
static_assert(((NV_ENC_RECONFIGURE_PARAMS_VER >> 16) & 0xFF) == 2, "RECONFIGURE_PARAMS revision");
static_assert(((NV_ENC_REGISTER_RESOURCE_VER >> 16) & 0xFF) == 5, "REGISTER_RESOURCE revision");
static_assert(((NV_ENC_CREATE_BITSTREAM_BUFFER_VER >> 16) & 0xFF) == 1, "CREATE_BITSTREAM_BUFFER revision");
static_assert(((NV_ENC_MAP_INPUT_RESOURCE_VER >> 16) & 0xFF) == 4, "MAP_INPUT_RESOURCE revision");
static_assert(((NV_ENC_PIC_PARAMS_VER >> 16) & 0xFF) == 7, "PIC_PARAMS revision");
static_assert(((NV_ENC_LOCK_BITSTREAM_VER >> 16) & 0xFF) == 2, "LOCK_BITSTREAM revision");

namespace {

std::atomic<bool> g_stop{false};

void on_sig(int) {
    g_stop.store(true, std::memory_order_relaxed);
}

BOOL WINAPI on_ctrl(DWORD) {
    g_stop.store(true, std::memory_order_relaxed);
    return TRUE;
}

template <typename T>
void safe_release(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

bool send_frame(SOCKET s, const uint8_t hdr[4], const uint8_t* payload, size_t payload_len) {
    size_t hdr_off = 0;
    size_t pay_off = 0;
    while ((hdr_off < 4 || pay_off < payload_len) && !g_stop.load(std::memory_order_relaxed)) {
        WSABUF bufs[2];
        DWORD count = 0;
        if (hdr_off < 4) {
            bufs[count].buf = reinterpret_cast<CHAR*>(const_cast<uint8_t*>(hdr + hdr_off));
            bufs[count].len = static_cast<ULONG>(4 - hdr_off);
            count++;
        }
        if (pay_off < payload_len) {
            bufs[count].buf = reinterpret_cast<CHAR*>(const_cast<uint8_t*>(payload + pay_off));
            bufs[count].len = static_cast<ULONG>(payload_len - pay_off);
            count++;
        }
        DWORD sent = 0;
        if (WSASend(s, bufs, count, &sent, 0, nullptr, nullptr) != 0 || sent == 0) {
            return false;
        }
        size_t rem = sent;
        if (hdr_off < 4) {
            size_t take = (4 - hdr_off < rem) ? (4 - hdr_off) : rem;
            hdr_off += take;
            rem -= take;
        }
        pay_off += rem;
    }
    return hdr_off == 4 && pay_off == payload_len;
}

// Bounded-QP VBR: minQP = floor (V0_QP_FLOOR_BASE normally, raised after an
// oversize AU, see v0_oversize_t), maxQP 36 (P/B) / 34 (I) but never below it.
constexpr uint32_t kMaxQpInter = 36;
constexpr uint32_t kMaxQpIntra = 34;

void apply_qp_bounds(NV_ENC_RC_PARAMS& rc, int floor) {
    const uint32_t f = static_cast<uint32_t>(floor);
    rc.minQP.qpInterP = f;
    rc.minQP.qpIntra = f;
    rc.minQP.qpInterB = f;
    rc.maxQP.qpInterP = std::max(kMaxQpInter, f);
    rc.maxQP.qpIntra = std::max(kMaxQpIntra, f);
    rc.maxQP.qpInterB = std::max(kMaxQpInter, f);
}

// Largest cursor patch read back on the single-GPU path (high-DPI and
// accessibility cursors reach 256 px and more). Larger shapes are clipped.
constexpr int kCursorStageMax = 512;

struct Config {
    std::string host = "127.0.0.1";
    int port = 5572;
    int width = 1920;
    int height = 1080;
    int fps = 60;
    int bitrate = 12000000;
    int gop = 120;              // periodic IDR, only for receivers without a back-channel
    int max_fps = -1;           // -1 = same as --fps, 0 = uncapped
    double idr_refresh_sec = 30.0; // safety IDR with a back-channel receiver, 0 = off
    double reconnect_sec = 10.0;   // 0 = exit on the first send failure
    double access_lost_sec = 30.0;
    int output_idx = 0;
    double duration_sec = 0.0;
    bool dry_run = false;
    bool probe = false;
    bool self_test = false;
    bool show_version = false;
    // --nvenc-api X.Y: use at most this NVENC API, as (major << 4) | minor like the
    // driver reports it; 0 = as high as the driver goes. Lets a new driver run the
    // path an older one takes.
    uint32_t nvenc_api_cap = 0;
};

struct DxgiNvenc {
    // Capture device (owns desktop output; equals `dev` when display is on NVIDIA GPU)
    ID3D11Device* cap_dev = nullptr;
    ID3D11DeviceContext* cap_ctx = nullptr;
    IDXGIOutputDuplication* dupl = nullptr;
    UINT cap_output_local = 0; // the chosen output's index on its own adapter (cap_dev's)
    bool dual_adapter = false;
    ID3D11Texture2D* cap_stage = nullptr; // CPU-read staging on iGPU (Optimus only)
    ID3D11Texture2D* nv_upload = nullptr; // BGRA upload target on NVIDIA GPU (Optimus only)

    // Encode device (always NVIDIA GPU)
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    UINT src_w = 0;
    UINT src_h = 0;

    // D3D11 VideoProcessor for GPU-only BGRA -> NV12 / resize
    ID3D11VideoDevice* vdev = nullptr;
    ID3D11VideoContext* vctx = nullptr;
    ID3D11VideoProcessorEnumerator* vpenum = nullptr;
    ID3D11VideoProcessor* vproc = nullptr;
    ID3D11VideoProcessorOutputView* vp_out_view = nullptr;

    ID3D11Texture2D* enc_tex = nullptr;
    ID3D11Texture2D* vp_in_tex = nullptr;
    // Staging texture for cursor readback in single-GPU mode. Grows (never shrinks)
    // to the largest cursor patch seen, up to kCursorStageMax per side.
    ID3D11Texture2D* cur_stage = nullptr;
    UINT cur_stage_w = 0;
    UINT cur_stage_h = 0;
    UINT cur_stage_fail_w = 0; // last size CreateTexture2D refused: not retried every frame
    UINT cur_stage_fail_h = 0;
    DXGI_FORMAT enc_fmt = DXGI_FORMAT_NV12;
    NV_ENC_BUFFER_FORMAT nv_fmt = NV_ENC_BUFFER_FORMAT_NV12;

    // Hardware mouse cursor state from IDXGIOutputDuplication
    bool ptr_visible = false;
    int ptr_x = 0;
    int ptr_y = 0;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO ptr_info{};
    std::vector<uint8_t> ptr_shape;
    std::vector<uint8_t> cur_patch;

    HMODULE nv_dll = nullptr;
    NV_ENCODE_API_FUNCTION_LIST nv{};
    // NVENC API agreed with the driver (nvenc_api_ver.h): the header's, or the
    // driver's maximum when that is older (R580 for GTX 900/1000 stops at 13.0).
    uint32_t nv_major = NVENCAPI_MAJOR_VERSION;
    uint32_t nv_minor = NVENCAPI_MINOR_VERSION;
    uint32_t drv_major = 0;
    uint32_t drv_minor = 0;
    uint32_t nv_api = NVENCAPI_VERSION;
    // Every struct version passed to NVENC goes through this: the header's
    // revision, stamped with the agreed API version.
    uint32_t ver(uint32_t header_ver) const { return n3_nvenc_restamp(header_ver, nv_api); }
    void* enc = nullptr;
    NV_ENC_REGISTERED_PTR reg_res = nullptr;
    NV_ENC_OUTPUT_PTR bitstream = nullptr;
    // Kept for nvEncReconfigureEncoder (QP floor after an oversize AU).
    NV_ENC_CONFIG enc_config{};
    NV_ENC_INITIALIZE_PARAMS init_params{};

    ~DxgiNvenc() { cleanup(); }

    void cleanup() {
        if (enc && nv.nvEncDestroyEncoder) {
            if (bitstream && nv.nvEncDestroyBitstreamBuffer) {
                nv.nvEncDestroyBitstreamBuffer(enc, bitstream);
                bitstream = nullptr;
            }
            if (reg_res && nv.nvEncUnregisterResource) {
                nv.nvEncUnregisterResource(enc, reg_res);
                reg_res = nullptr;
            }
            nv.nvEncDestroyEncoder(enc);
            enc = nullptr;
        }
        if (nv_dll) {
            FreeLibrary(nv_dll);
            nv_dll = nullptr;
        }
        safe_release(vp_out_view);
        safe_release(vproc);
        safe_release(vpenum);
        safe_release(vctx);
        safe_release(vdev);
        safe_release(cur_stage);
        cur_stage_w = cur_stage_h = 0;
        cur_stage_fail_w = cur_stage_fail_h = 0;
        safe_release(vp_in_tex);
        safe_release(enc_tex);
        safe_release(nv_upload);
        safe_release(cap_stage);
        safe_release(dupl);
        if (dual_adapter) {
            safe_release(cap_ctx);
            safe_release(cap_dev);
        } else {
            cap_ctx = nullptr;
            cap_dev = nullptr;
        }
        safe_release(ctx);
        safe_release(dev);
    }

    bool init_dxgi(const Config& cfg) {
        IDXGIFactory1* fac = nullptr;
        HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&fac));
        if (FAILED(hr) || !fac) {
            std::fprintf(stderr, "CreateDXGIFactory1 failed: 0x%08lx\n", static_cast<unsigned long>(hr));
            return false;
        }

        IDXGIAdapter1* nv_adapter = nullptr;
        IDXGIAdapter1* cap_adapter = nullptr;
        IDXGIOutput1* chosen_output = nullptr;
        LUID nv_luid{};
        LUID cap_luid{};

        // Pass 1: --output N is the N-th desktop output counted over all adapters,
        // the same count as the app's monitor list (SM_CMONITORS). On an Optimus
        // laptop the panel hangs off the iGPU and an external monitor often off the
        // NVIDIA GPU; a per-adapter index could never reach that monitor. NVENC runs
        // on the NVIDIA adapter that owns the chosen output (zero-copy) when there is
        // one, else on the first NVIDIA adapter.
        IDXGIAdapter1* first_nv = nullptr;
        LUID first_nv_luid{};
        int desktop_outputs = 0;
        for (UINT ai = 0;; ++ai) {
            IDXGIAdapter1* ad = nullptr;
            if (FAILED(fac->EnumAdapters1(ai, &ad)) || !ad) break;
            DXGI_ADAPTER_DESC1 desc{};
            ad->GetDesc1(&desc);
            if (desc.VendorId == 0x10DE && !first_nv) {
                first_nv = ad;
                first_nv->AddRef();
                first_nv_luid = desc.AdapterLuid;
            }
            for (UINT oi = 0; !chosen_output; ++oi) {
                IDXGIOutput* out = nullptr;
                if (FAILED(ad->EnumOutputs(oi, &out)) || !out) break;
                DXGI_OUTPUT_DESC od{};
                const bool on_desktop = SUCCEEDED(out->GetDesc(&od)) && od.AttachedToDesktop;
                if (on_desktop && desktop_outputs++ == cfg.output_idx) {
                    IDXGIOutput1* out1 = nullptr;
                    if (SUCCEEDED(out->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void**>(&out1))) && out1) {
                        cap_adapter = ad;
                        cap_adapter->AddRef();
                        cap_luid = desc.AdapterLuid;
                        cap_output_local = oi;
                        chosen_output = out1;
                        if (desc.VendorId == 0x10DE) {
                            nv_adapter = ad;
                            nv_adapter->AddRef();
                            nv_luid = desc.AdapterLuid;
                        }
                    }
                }
                out->Release();
            }
            ad->Release();
        }
        fac->Release();
        if (!nv_adapter && first_nv) {
            nv_adapter = first_nv;
            nv_luid = first_nv_luid;
            first_nv = nullptr;
        }
        safe_release(first_nv);

        if (!nv_adapter) {
            safe_release(chosen_output);
            safe_release(cap_adapter);
            std::fprintf(stderr, "No NVIDIA GPU adapter found for NVENC\n");
            return false;
        }
        if (!cfg.self_test && (!cap_adapter || !chosen_output)) {
            safe_release(chosen_output);
            safe_release(cap_adapter);
            safe_release(nv_adapter);
            std::fprintf(stderr, "No desktop output %d found for DXGI Desktop Duplication (%d on the desktop)\n",
                         cfg.output_idx, desktop_outputs);
            return false;
        }

        D3D_FEATURE_LEVEL fl_in = D3D_FEATURE_LEVEL_11_0;
        D3D_FEATURE_LEVEL fl_out{};
        UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
        hr = D3D11CreateDevice(
            nv_adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
            &fl_in, 1, D3D11_SDK_VERSION, &dev, &fl_out, &ctx);
        nv_adapter->Release();
        if (FAILED(hr) || !dev || !ctx) {
            safe_release(chosen_output);
            safe_release(cap_adapter);
            std::fprintf(stderr, "D3D11CreateDevice(NVIDIA) failed: 0x%08lx\n", static_cast<unsigned long>(hr));
            return false;
        }

        if (!cfg.self_test) {
            bool same = (nv_luid.LowPart == cap_luid.LowPart && nv_luid.HighPart == cap_luid.HighPart);
            dual_adapter = !same;
            if (same) {
                cap_dev = dev;
                cap_ctx = ctx;
                cap_adapter->Release();
            } else {
                D3D_FEATURE_LEVEL cfl{};
                hr = D3D11CreateDevice(
                    cap_adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                    &fl_in, 1, D3D11_SDK_VERSION, &cap_dev, &cfl, &cap_ctx);
                cap_adapter->Release();
                if (FAILED(hr) || !cap_dev || !cap_ctx) {
                    chosen_output->Release();
                    std::fprintf(stderr, "D3D11CreateDevice(capture iGPU) failed: 0x%08lx\n", static_cast<unsigned long>(hr));
                    return false;
                }
            }

            hr = chosen_output->DuplicateOutput(cap_dev, &dupl);
            if (FAILED(hr) || !dupl) {
                IDXGIOutput5* out5 = nullptr;
                if (SUCCEEDED(chosen_output->QueryInterface(__uuidof(IDXGIOutput5), reinterpret_cast<void**>(&out5))) && out5) {
                    DXGI_FORMAT fmts[] = { DXGI_FORMAT_B8G8R8A8_UNORM };
                    hr = out5->DuplicateOutput1(cap_dev, 0, 1, fmts, &dupl);
                    out5->Release();
                }
            }
            chosen_output->Release();
            if (FAILED(hr) || !dupl) {
                std::fprintf(stderr, "DuplicateOutput failed: 0x%08lx\n", static_cast<unsigned long>(hr));
                return false;
            }

            DXGI_OUTDUPL_DESC dd{};
            dupl->GetDesc(&dd);
            src_w = dd.ModeDesc.Width;
            src_h = dd.ModeDesc.Height;

            if (dual_adapter) {
                D3D11_TEXTURE2D_DESC sd{};
                sd.Width = src_w;
                sd.Height = src_h;
                sd.MipLevels = 1;
                sd.ArraySize = 1;
                sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                sd.SampleDesc.Count = 1;
                sd.Usage = D3D11_USAGE_STAGING;
                sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(cap_dev->CreateTexture2D(&sd, nullptr, &cap_stage)) || !cap_stage) {
                    std::fprintf(stderr, "CreateTexture2D(cap_stage) failed\n");
                    return false;
                }
                D3D11_TEXTURE2D_DESC ud{};
                ud.Width = src_w;
                ud.Height = src_h;
                ud.MipLevels = 1;
                ud.ArraySize = 1;
                ud.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                ud.SampleDesc.Count = 1;
                ud.Usage = D3D11_USAGE_DEFAULT;
                ud.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                if (FAILED(dev->CreateTexture2D(&ud, nullptr, &nv_upload)) || !nv_upload) {
                    std::fprintf(stderr, "CreateTexture2D(nv_upload) failed\n");
                    return false;
                }
            }
        } else {
            safe_release(chosen_output);
            safe_release(cap_adapter);
            src_w = static_cast<UINT>(cfg.width);
            src_h = static_cast<UINT>(cfg.height);
        }

        hr = dev->QueryInterface(__uuidof(ID3D11VideoDevice), reinterpret_cast<void**>(&vdev));
        if (SUCCEEDED(hr) && vdev) {
            hr = ctx->QueryInterface(__uuidof(ID3D11VideoContext), reinterpret_cast<void**>(&vctx));
        }
        return init_video_processor(cfg);
    }

    bool init_video_processor(const Config& cfg) {
        safe_release(vp_out_view);
        safe_release(vproc);
        safe_release(vpenum);
        safe_release(vp_in_tex);
        safe_release(enc_tex);

        D3D11_TEXTURE2D_DESC td{};
        td.Width = static_cast<UINT>(cfg.width);
        td.Height = static_cast<UINT>(cfg.height);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        if (vdev && vctx) {
            enc_fmt = DXGI_FORMAT_NV12;
            nv_fmt = NV_ENC_BUFFER_FORMAT_NV12;
            td.Format = enc_fmt;
            HRESULT hr = dev->CreateTexture2D(&td, nullptr, &enc_tex);
            if (SUCCEEDED(hr) && enc_tex) {
                D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
                cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
                cd.InputWidth = src_w;
                cd.InputHeight = src_h;
                cd.OutputWidth = static_cast<UINT>(cfg.width);
                cd.OutputHeight = static_cast<UINT>(cfg.height);
                cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
                if (SUCCEEDED(vdev->CreateVideoProcessorEnumerator(&cd, &vpenum)) &&
                    SUCCEEDED(vdev->CreateVideoProcessor(vpenum, 0, &vproc))) {
                    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
                    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
                    if (FAILED(vdev->CreateVideoProcessorOutputView(enc_tex, vpenum, &ovd, &vp_out_view))) {
                        safe_release(vp_out_view);
                    } else {
                        // Explicit sRGB (0-255) -> BT.709 Limited YCbCr (16-235) prevents dark-scene black-level shift
                        D3D11_VIDEO_PROCESSOR_COLOR_SPACE in_cs{};
                        in_cs.Usage = 0;
                        in_cs.RGB_Range = 0; // full 0-255
                        in_cs.YCbCr_Matrix = 1; // BT.709
                        in_cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
                        vctx->VideoProcessorSetStreamColorSpace(vproc, 0, &in_cs);

                        D3D11_VIDEO_PROCESSOR_COLOR_SPACE out_cs{};
                        out_cs.Usage = 0;
                        out_cs.RGB_Range = 1; // studio 16-235
                        out_cs.YCbCr_Matrix = 1; // BT.709
                        out_cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
                        vctx->VideoProcessorSetOutputColorSpace(vproc, &out_cs);
                    }
                }
            }
        }

        if (!vp_out_view) {
            safe_release(vproc);
            safe_release(vpenum);
            safe_release(enc_tex);
            if (src_w != static_cast<UINT>(cfg.width) || src_h != static_cast<UINT>(cfg.height)) {
                std::fprintf(stderr, "D3D11 VideoProcessor unavailable for %ux%u -> %dx%d scaling\n",
                             src_w, src_h, cfg.width, cfg.height);
                return false;
            }
            enc_fmt = DXGI_FORMAT_B8G8R8A8_UNORM;
            nv_fmt = NV_ENC_BUFFER_FORMAT_ARGB;
            td.Format = enc_fmt;
            HRESULT hr = dev->CreateTexture2D(&td, nullptr, &enc_tex);
            if (FAILED(hr) || !enc_tex) {
                std::fprintf(stderr, "CreateTexture2D(BGRA) failed: 0x%08lx\n", static_cast<unsigned long>(hr));
                return false;
            }
        }
        return true;
    }

    bool reacquire_duplication(const Config& cfg) {
        safe_release(dupl);
        IDXGIDevice* dxgidev = nullptr;
        if (FAILED(cap_dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgidev))) || !dxgidev) {
            return false;
        }
        IDXGIAdapter* ad = nullptr;
        HRESULT hr = dxgidev->GetAdapter(&ad);
        dxgidev->Release();
        if (FAILED(hr) || !ad) return false;

        IDXGIOutput* out = nullptr;
        hr = ad->EnumOutputs(cap_output_local, &out);
        ad->Release();
        if (FAILED(hr) || !out) return false;

        IDXGIOutput1* out1 = nullptr;
        hr = out->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void**>(&out1));
        out->Release();
        if (FAILED(hr) || !out1) return false;

        hr = out1->DuplicateOutput(cap_dev, &dupl);
        if (FAILED(hr) || !dupl) {
            IDXGIOutput5* out5 = nullptr;
            if (SUCCEEDED(out1->QueryInterface(__uuidof(IDXGIOutput5), reinterpret_cast<void**>(&out5))) && out5) {
                DXGI_FORMAT fmts[] = { DXGI_FORMAT_B8G8R8A8_UNORM };
                hr = out5->DuplicateOutput1(cap_dev, 0, 1, fmts, &dupl);
                out5->Release();
            }
        }
        out1->Release();
        if (FAILED(hr) || !dupl) return false;

        DXGI_OUTDUPL_DESC dd{};
        dupl->GetDesc(&dd);
        // Rebuild on a size change, and also when an earlier attempt failed half-way
        // and left a size-dependent resource released (a retry must never see the new
        // size, skip the rebuild and hand a null texture to CopyResource).
        const bool missing = (dual_adapter && (!cap_stage || !nv_upload)) ||
                             (enc_fmt == DXGI_FORMAT_NV12 && vdev && vctx && enc_tex && !vp_out_view);
        if (dd.ModeDesc.Width != src_w || dd.ModeDesc.Height != src_h || missing) {
            src_w = dd.ModeDesc.Width;
            src_h = dd.ModeDesc.Height;
            if (dual_adapter) {
                safe_release(cap_stage);
                safe_release(nv_upload);
                D3D11_TEXTURE2D_DESC sd{};
                sd.Width = src_w; sd.Height = src_h; sd.MipLevels = 1; sd.ArraySize = 1;
                sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1;
                sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(cap_dev->CreateTexture2D(&sd, nullptr, &cap_stage)) || !cap_stage) {
                    safe_release(cap_stage);
                    return false;
                }
                D3D11_TEXTURE2D_DESC ud{};
                ud.Width = src_w; ud.Height = src_h; ud.MipLevels = 1; ud.ArraySize = 1;
                ud.Format = DXGI_FORMAT_B8G8R8A8_UNORM; ud.SampleDesc.Count = 1;
                ud.Usage = D3D11_USAGE_DEFAULT;
                ud.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                if (FAILED(dev->CreateTexture2D(&ud, nullptr, &nv_upload)) || !nv_upload) {
                    safe_release(nv_upload);
                    return false;
                }
            }
            if (vdev && vctx && enc_tex) {
                safe_release(vp_out_view);
                safe_release(vproc);
                safe_release(vpenum);
                safe_release(vp_in_tex);
                D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
                cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
                cd.InputWidth = src_w; cd.InputHeight = src_h;
                cd.OutputWidth = static_cast<UINT>(cfg.width);
                cd.OutputHeight = static_cast<UINT>(cfg.height);
                cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
                if (SUCCEEDED(vdev->CreateVideoProcessorEnumerator(&cd, &vpenum)) &&
                    SUCCEEDED(vdev->CreateVideoProcessor(vpenum, 0, &vproc))) {
                    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
                    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
                    if (SUCCEEDED(vdev->CreateVideoProcessorOutputView(enc_tex, vpenum, &ovd, &vp_out_view))) {
                        D3D11_VIDEO_PROCESSOR_COLOR_SPACE in_cs{};
                        in_cs.RGB_Range = 0; in_cs.YCbCr_Matrix = 1;
                        in_cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
                        vctx->VideoProcessorSetStreamColorSpace(vproc, 0, &in_cs);
                        D3D11_VIDEO_PROCESSOR_COLOR_SPACE out_cs{};
                        out_cs.RGB_Range = 1; out_cs.YCbCr_Matrix = 1;
                        out_cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
                        vctx->VideoProcessorSetOutputColorSpace(vproc, &out_cs);
                    }
                }
                if (enc_fmt == DXGI_FORMAT_NV12 && !vp_out_view) {
                    std::fprintf(stderr, "Failed recreating VideoProcessor for NV12 after resolution change\n");
                    return false;
                }
            }
        }
        ptr_shape.clear();
        return true;
    }

    bool init_nvenc(const Config& cfg) {
        nv_dll = LoadLibraryA("nvEncodeAPI64.dll");
        if (!nv_dll) {
            std::fprintf(stderr, "LoadLibraryA(nvEncodeAPI64.dll) failed\n");
            return false;
        }

        using FnMaxVersion = NVENCSTATUS(NVENCAPI*)(uint32_t*);
        auto max_version = reinterpret_cast<FnMaxVersion>(
            GetProcAddress(nv_dll, "NvEncodeAPIGetMaxSupportedVersion"));
        uint32_t driver_max = 0;
        if (!max_version || max_version(&driver_max) != NV_ENC_SUCCESS) {
            std::fprintf(stderr, "NvEncodeAPIGetMaxSupportedVersion failed: the NVIDIA driver is too old "
                                 "(NVENC API %u.%u or newer is needed, R550 / 551.76 or newer)\n",
                         N3_NVENC_MIN_MAJOR, N3_NVENC_MIN_MINOR);
            return false;
        }
        drv_major = driver_max >> 4;
        drv_minor = driver_max & 0xFu;
        const uint32_t usable = (cfg.nvenc_api_cap && cfg.nvenc_api_cap < driver_max) ? cfg.nvenc_api_cap : driver_max;
        if (!n3_nvenc_pick(usable, NVENCAPI_MAJOR_VERSION, NVENCAPI_MINOR_VERSION, &nv_major, &nv_minor)) {
            std::fprintf(stderr, "NVENC API %u.%u is too old: this sender needs %u.%u or newer "
                                 "(NVIDIA driver R550 / 551.76 or newer; this driver goes up to %u.%u).\n",
                         nv_major, nv_minor, N3_NVENC_MIN_MAJOR, N3_NVENC_MIN_MINOR, drv_major, drv_minor);
            return false;
        }
        nv_api = n3_nvenc_api(nv_major, nv_minor);
        if (nv_api != static_cast<uint32_t>(NVENCAPI_VERSION)) {
            std::fprintf(stderr, "NVENC API %u.%u (driver maximum %u.%u; sender built for %u.%u)\n",
                         nv_major, nv_minor, drv_major, drv_minor,
                         static_cast<unsigned>(NVENCAPI_MAJOR_VERSION), static_cast<unsigned>(NVENCAPI_MINOR_VERSION));
            std::fflush(stderr);
        }

        using FnCreateInstance = NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);
        auto create_inst = reinterpret_cast<FnCreateInstance>(
            GetProcAddress(nv_dll, "NvEncodeAPICreateInstance"));
        if (!create_inst) {
            std::fprintf(stderr, "NvEncodeAPICreateInstance not found\n");
            return false;
        }

        std::memset(&nv, 0, sizeof(nv));
        nv.version = ver(NV_ENCODE_API_FUNCTION_LIST_VER);
        NVENCSTATUS st = create_inst(&nv);
        if (st != NV_ENC_SUCCESS) {
            std::fprintf(stderr, "NvEncodeAPICreateInstance failed: %d (NVENC API %u.%u)\n",
                         static_cast<int>(st), nv_major, nv_minor);
            return false;
        }

        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open_p{};
        open_p.version = ver(NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER);
        open_p.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
        open_p.device = dev;
        open_p.apiVersion = nv_api;
        st = nv.nvEncOpenEncodeSessionEx(&open_p, &enc);
        if (st != NV_ENC_SUCCESS || !enc) {
            std::fprintf(stderr, "nvEncOpenEncodeSessionEx failed: %d (NVENC API %u.%u, driver maximum %u.%u)\n",
                         static_cast<int>(st), nv_major, nv_minor, drv_major, drv_minor);
            return false;
        }

        NV_ENC_PRESET_CONFIG preset_cfg{};
        preset_cfg.version = ver(NV_ENC_PRESET_CONFIG_VER);
        preset_cfg.presetCfg.version = ver(NV_ENC_CONFIG_VER);
        st = nv.nvEncGetEncodePresetConfigEx(
            enc, NV_ENC_CODEC_H264_GUID, NV_ENC_PRESET_P1_GUID,
            NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &preset_cfg);
        if (st != NV_ENC_SUCCESS) {
            std::fprintf(stderr, "nvEncGetEncodePresetConfigEx failed: %d\n", static_cast<int>(st));
            return false;
        }

        // Bounded-QP VBR + 2-frame VBV + BT.709 VUI eliminates 1-2s dark-screen IDR pumping
        // while preserving zero-reorder, zero-B-frame ultra-low latency.
        // Rate control sees the real (capped) encode rate.
        const int enc_fps = (cfg.max_fps > 0 && cfg.max_fps < cfg.fps) ? cfg.max_fps : cfg.fps;
        NV_ENC_CONFIG& enc_cfg = enc_config;
        enc_cfg = preset_cfg.presetCfg;
        enc_cfg.version = ver(NV_ENC_CONFIG_VER);
        // Infinite GOP: every IDR is forced by the sender (connect, receiver
        // request, legacy --gop cadence or safety refresh), never inserted by NVENC.
        enc_cfg.gopLength = NVENC_INFINITE_GOPLENGTH;
        enc_cfg.frameIntervalP = 1; // IPPP only, zero B-frames
        enc_cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
        enc_cfg.rcParams.averageBitRate = static_cast<uint32_t>(cfg.bitrate);
        enc_cfg.rcParams.maxBitRate = static_cast<uint32_t>(cfg.bitrate);
        enc_cfg.rcParams.vbvBufferSize = static_cast<uint32_t>((cfg.bitrate / enc_fps) * 2);
        enc_cfg.rcParams.vbvInitialDelay = enc_cfg.rcParams.vbvBufferSize;
        enc_cfg.rcParams.lowDelayKeyFrameScale = 2;
        enc_cfg.rcParams.enableMinQP = 1;
        enc_cfg.rcParams.enableMaxQP = 1;
        apply_qp_bounds(enc_cfg.rcParams, V0_QP_FLOOR_BASE);
        enc_cfg.encodeCodecConfig.h264Config.idrPeriod = NVENC_INFINITE_GOPLENGTH;
        enc_cfg.encodeCodecConfig.h264Config.outputAUD = 1;
        enc_cfg.encodeCodecConfig.h264Config.repeatSPSPPS = 1;
        enc_cfg.encodeCodecConfig.h264Config.disableSPSPPS = 0;
        enc_cfg.encodeCodecConfig.h264Config.h264VUIParameters.videoSignalTypePresentFlag = 1;
        enc_cfg.encodeCodecConfig.h264Config.h264VUIParameters.videoFullRangeFlag = 0;
        enc_cfg.encodeCodecConfig.h264Config.h264VUIParameters.colourDescriptionPresentFlag = 1;
        enc_cfg.encodeCodecConfig.h264Config.h264VUIParameters.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        enc_cfg.encodeCodecConfig.h264Config.h264VUIParameters.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
        enc_cfg.encodeCodecConfig.h264Config.h264VUIParameters.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;

        NV_ENC_INITIALIZE_PARAMS& init_p = init_params;
        init_p = NV_ENC_INITIALIZE_PARAMS{};
        init_p.version = ver(NV_ENC_INITIALIZE_PARAMS_VER);
        init_p.encodeGUID = NV_ENC_CODEC_H264_GUID;
        init_p.presetGUID = NV_ENC_PRESET_P1_GUID;
        init_p.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        init_p.encodeWidth = static_cast<uint32_t>(cfg.width);
        init_p.encodeHeight = static_cast<uint32_t>(cfg.height);
        init_p.darWidth = static_cast<uint32_t>(cfg.width);
        init_p.darHeight = static_cast<uint32_t>(cfg.height);
        init_p.frameRateNum = static_cast<uint32_t>(enc_fps);
        init_p.frameRateDen = 1;
        init_p.enablePTD = 1;
        init_p.encodeConfig = &enc_cfg;

        st = nv.nvEncInitializeEncoder(enc, &init_p);
        if (st != NV_ENC_SUCCESS) {
            std::fprintf(stderr, "nvEncInitializeEncoder failed: %d\n", static_cast<int>(st));
            return false;
        }

        NV_ENC_REGISTER_RESOURCE rr{};
        rr.version = ver(NV_ENC_REGISTER_RESOURCE_VER);
        rr.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        rr.width = static_cast<uint32_t>(cfg.width);
        rr.height = static_cast<uint32_t>(cfg.height);
        rr.resourceToRegister = enc_tex;
        rr.bufferFormat = nv_fmt;
        rr.bufferUsage = NV_ENC_INPUT_IMAGE;
        st = nv.nvEncRegisterResource(enc, &rr);
        if (st != NV_ENC_SUCCESS) {
            std::fprintf(stderr, "nvEncRegisterResource failed: %d\n", static_cast<int>(st));
            return false;
        }
        reg_res = rr.registeredResource;

        NV_ENC_CREATE_BITSTREAM_BUFFER cb{};
        cb.version = ver(NV_ENC_CREATE_BITSTREAM_BUFFER_VER);
        st = nv.nvEncCreateBitstreamBuffer(enc, &cb);
        if (st != NV_ENC_SUCCESS) {
            std::fprintf(stderr, "nvEncCreateBitstreamBuffer failed: %d\n", static_cast<int>(st));
            return false;
        }
        bitstream = cb.bitstreamBuffer;
        return true;
    }

    // Raise or lower the encoder's minimum QP without a new session (no IDR here;
    // the caller forces one). Returns false if the driver refused.
    bool set_qp_floor(int floor) {
        if (!enc || !nv.nvEncReconfigureEncoder) return false;
        apply_qp_bounds(enc_config.rcParams, floor);
        NV_ENC_RECONFIGURE_PARAMS rp{};
        rp.version = ver(NV_ENC_RECONFIGURE_PARAMS_VER);
        rp.reInitEncodeParams = init_params;
        rp.reInitEncodeParams.encodeConfig = &enc_config;
        rp.resetEncoder = 0;
        rp.forceIDR = 0;
        return nv.nvEncReconfigureEncoder(enc, &rp) == NV_ENC_SUCCESS;
    }

    // Make cur_stage at least pw x ph. Recreated only when a larger patch shows
    // up, so an unchanged cursor costs no allocation per frame.
    bool ensure_cursor_stage(int pw, int ph) {
        const UINT w = static_cast<UINT>(pw);
        const UINT h = static_cast<UINT>(ph);
        if (cur_stage && w <= cur_stage_w && h <= cur_stage_h) return true;
        // Round up to 64 px (at least 128) so a cursor growing a few pixels at a
        // time does not recreate the texture each frame.
        const auto round_up = [](UINT v) {
            UINT r = std::max<UINT>(128u, (v + 63u) & ~63u);
            return std::min<UINT>(r, static_cast<UINT>(kCursorStageMax));
        };
        const UINT nw = round_up(std::max(w, cur_stage_w));
        const UINT nh = round_up(std::max(h, cur_stage_h));
        if (nw == cur_stage_fail_w && nh == cur_stage_fail_h) return false;
        safe_release(cur_stage);
        cur_stage_w = cur_stage_h = 0;
        D3D11_TEXTURE2D_DESC csd{};
        csd.Width = nw;
        csd.Height = nh;
        csd.MipLevels = 1;
        csd.ArraySize = 1;
        csd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        csd.SampleDesc.Count = 1;
        csd.Usage = D3D11_USAGE_STAGING;
        csd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateTexture2D(&csd, nullptr, &cur_stage)) || !cur_stage) {
            cur_stage = nullptr;
            cur_stage_fail_w = nw;
            cur_stage_fail_h = nh;
            return false;
        }
        cur_stage_w = nw;
        cur_stage_h = nh;
        cur_stage_fail_w = cur_stage_fail_h = 0;
        return true;
    }

    void update_pointer(const DXGI_OUTDUPL_FRAME_INFO& fi) {
        if (fi.LastMouseUpdateTime.QuadPart != 0) {
            ptr_visible = (fi.PointerPosition.Visible != FALSE);
            ptr_x = fi.PointerPosition.Position.x;
            ptr_y = fi.PointerPosition.Position.y;
        }
        if (fi.PointerShapeBufferSize > 0) {
            ptr_shape.resize(fi.PointerShapeBufferSize);
            UINT req = 0;
            if (FAILED(dupl->GetFramePointerShape(
                    fi.PointerShapeBufferSize, ptr_shape.data(), &req, &ptr_info))) {
                ptr_shape.clear();
            }
        }
    }

    void composite_cursor_patch(uint8_t* dst, int pw, int ph, int ox, int oy) const {
        const int cw = static_cast<int>(ptr_info.Width);
        const int ch = (ptr_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME)
                           ? static_cast<int>(ptr_info.Height / 2)
                           : static_cast<int>(ptr_info.Height);
        const int pitch = static_cast<int>(ptr_info.Pitch);
        if (cw <= 0 || ch <= 0 || pitch <= 0) return;

        for (int row = 0; row < ph; ++row) {
            const int sy = oy + row;
            if (sy < 0 || sy >= ch) continue;
            uint8_t* drow = dst + static_cast<size_t>(row) * static_cast<size_t>(pw) * 4u;
            for (int col = 0; col < pw; ++col) {
                const int sx = ox + col;
                if (sx < 0 || sx >= cw) continue;
                uint8_t* dp = drow + static_cast<size_t>(col) * 4u;

                if (ptr_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
                    const size_t and_off = static_cast<size_t>(sy) * static_cast<size_t>(pitch) + static_cast<size_t>(sx / 8);
                    const size_t xor_off = static_cast<size_t>(sy + ch) * static_cast<size_t>(pitch) + static_cast<size_t>(sx / 8);
                    if (xor_off >= ptr_shape.size()) continue;
                    const uint8_t bit = static_cast<uint8_t>(0x80u >> (sx & 7));
                    const bool and_b = (ptr_shape[and_off] & bit) != 0;
                    const bool xor_b = (ptr_shape[xor_off] & bit) != 0;
                    if (!and_b && !xor_b) {
                        dp[0] = 0; dp[1] = 0; dp[2] = 0; dp[3] = 255;
                    } else if (!and_b && xor_b) {
                        dp[0] = 255; dp[1] = 255; dp[2] = 255; dp[3] = 255;
                    } else if (and_b && xor_b) {
                        dp[0] ^= 255; dp[1] ^= 255; dp[2] ^= 255;
                    }
                } else if (ptr_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
                    const size_t off = static_cast<size_t>(sy) * static_cast<size_t>(pitch) + static_cast<size_t>(sx) * 4u;
                    if (off + 3 >= ptr_shape.size()) continue;
                    const uint32_t a = ptr_shape[off + 3];
                    if (a == 255) {
                        dp[0] = ptr_shape[off + 0];
                        dp[1] = ptr_shape[off + 1];
                        dp[2] = ptr_shape[off + 2];
                        dp[3] = 255;
                    } else if (a > 0) {
                        const uint32_t inv = 255u - a;
                        dp[0] = static_cast<uint8_t>((ptr_shape[off + 0] * a + dp[0] * inv) / 255u);
                        dp[1] = static_cast<uint8_t>((ptr_shape[off + 1] * a + dp[1] * inv) / 255u);
                        dp[2] = static_cast<uint8_t>((ptr_shape[off + 2] * a + dp[2] * inv) / 255u);
                        dp[3] = 255;
                    }
                } else if (ptr_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
                    const size_t off = static_cast<size_t>(sy) * static_cast<size_t>(pitch) + static_cast<size_t>(sx) * 4u;
                    if (off + 3 >= ptr_shape.size()) continue;
                    if (ptr_shape[off + 3] != 0) {
                        dp[0] ^= ptr_shape[off + 0];
                        dp[1] ^= ptr_shape[off + 1];
                        dp[2] ^= ptr_shape[off + 2];
                    } else {
                        dp[0] = ptr_shape[off + 0];
                        dp[1] = ptr_shape[off + 1];
                        dp[2] = ptr_shape[off + 2];
                        dp[3] = 255;
                    }
                }
            }
        }
    }

    bool convert_to_enc_tex(ID3D11Texture2D* desktop_tex) {
        ID3D11Texture2D* nv_src = desktop_tex;
        // A failed reacquire_duplication can leave these released; never dereference them.
        if (!desktop_tex || !enc_tex) return false;
        if (dual_adapter && (!cap_stage || !nv_upload)) return false;
        if (enc_fmt == DXGI_FORMAT_NV12 && !vp_out_view) return false;
        if (dual_adapter) {
            cap_ctx->CopyResource(cap_stage, desktop_tex);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(cap_ctx->Map(cap_stage, 0, D3D11_MAP_READ, 0, &mapped))) {
                return false;
            }
            ctx->UpdateSubresource(nv_upload, 0, nullptr, mapped.pData, mapped.RowPitch, 0);

            if (ptr_visible && !ptr_shape.empty()) {
                const int cw = static_cast<int>(ptr_info.Width);
                const int ch = (ptr_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME)
                                   ? static_cast<int>(ptr_info.Height / 2)
                                   : static_cast<int>(ptr_info.Height);
                const int x0 = std::max(0, ptr_x);
                const int y0 = std::max(0, ptr_y);
                const int x1 = std::min(static_cast<int>(src_w), ptr_x + cw);
                const int y1 = std::min(static_cast<int>(src_h), ptr_y + ch);
                if (x1 > x0 && y1 > y0) {
                    const int pw = x1 - x0;
                    const int ph = y1 - y0;
                    cur_patch.resize(static_cast<size_t>(pw) * static_cast<size_t>(ph) * 4u);
                    const auto* src_bytes = static_cast<const uint8_t*>(mapped.pData);
                    for (int r = 0; r < ph; ++r) {
                        std::memcpy(
                            cur_patch.data() + static_cast<size_t>(r) * static_cast<size_t>(pw) * 4u,
                            src_bytes + static_cast<size_t>(y0 + r) * mapped.RowPitch + static_cast<size_t>(x0) * 4u,
                            static_cast<size_t>(pw) * 4u);
                    }
                    composite_cursor_patch(cur_patch.data(), pw, ph, x0 - ptr_x, y0 - ptr_y);
                    D3D11_BOX box{};
                    box.left = static_cast<UINT>(x0);
                    box.top = static_cast<UINT>(y0);
                    box.right = static_cast<UINT>(x1);
                    box.bottom = static_cast<UINT>(y1);
                    box.front = 0;
                    box.back = 1;
                    ctx->UpdateSubresource(nv_upload, 0, &box, cur_patch.data(), static_cast<UINT>(pw * 4), 0);
                }
            }
            cap_ctx->Unmap(cap_stage, 0);
            nv_src = nv_upload;
        } else if (ptr_visible && !ptr_shape.empty()) {
            // Single-adapter dGPU zero-copy path: copy desktop to vp_in_tex + blend tiny cursor sub-rect
            if (!vp_in_tex) {
                D3D11_TEXTURE2D_DESC d{};
                desktop_tex->GetDesc(&d);
                d.Usage = D3D11_USAGE_DEFAULT;
                d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                d.CPUAccessFlags = 0;
                d.MiscFlags = 0;
                if (FAILED(dev->CreateTexture2D(&d, nullptr, &vp_in_tex)) || !vp_in_tex) {
                    return false;
                }
            }
            ctx->CopyResource(vp_in_tex, desktop_tex);
            const int cw = static_cast<int>(ptr_info.Width);
            const int ch = (ptr_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME)
                               ? static_cast<int>(ptr_info.Height / 2)
                               : static_cast<int>(ptr_info.Height);
            const int x0 = std::max(0, ptr_x);
            const int y0 = std::max(0, ptr_y);
            // Same patch as the Optimus path, clipped to kCursorStageMax per side.
            const int x1 = std::min({static_cast<int>(src_w), ptr_x + cw, x0 + kCursorStageMax});
            const int y1 = std::min({static_cast<int>(src_h), ptr_y + ch, y0 + kCursorStageMax});
            const int pw = x1 - x0;
            const int ph = y1 - y0;
            if (pw > 0 && ph > 0) {
                if (ensure_cursor_stage(pw, ph)) {
                    D3D11_BOX sbox{static_cast<UINT>(x0), static_cast<UINT>(y0), 0,
                                   static_cast<UINT>(x1), static_cast<UINT>(y1), 1};
                    ctx->CopySubresourceRegion(cur_stage, 0, 0, 0, 0, vp_in_tex, 0, &sbox);
                    D3D11_MAPPED_SUBRESOURCE cm{};
                    if (SUCCEEDED(ctx->Map(cur_stage, 0, D3D11_MAP_READ, 0, &cm))) {
                        cur_patch.resize(static_cast<size_t>(pw) * static_cast<size_t>(ph) * 4u);
                        const auto* sb = static_cast<const uint8_t*>(cm.pData);
                        for (int r = 0; r < ph; ++r) {
                            std::memcpy(
                                cur_patch.data() + static_cast<size_t>(r) * static_cast<size_t>(pw) * 4u,
                                sb + static_cast<size_t>(r) * cm.RowPitch,
                                static_cast<size_t>(pw) * 4u);
                        }
                        ctx->Unmap(cur_stage, 0);
                        composite_cursor_patch(cur_patch.data(), pw, ph, x0 - ptr_x, y0 - ptr_y);
                        ctx->UpdateSubresource(vp_in_tex, 0, &sbox, cur_patch.data(), static_cast<UINT>(pw * 4), 0);
                    }
                }
            }
            nv_src = vp_in_tex;
        }

        if (vp_out_view && vdev && vctx && vpenum && vproc) {
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
            ivd.FourCC = 0;
            ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
            ivd.Texture2D.MipSlice = 0;
            ivd.Texture2D.ArraySlice = 0;
            ID3D11Texture2D* src_for_vp = nv_src;
            ID3D11VideoProcessorInputView* in_view = nullptr;
            HRESULT hr_iv = vdev->CreateVideoProcessorInputView(src_for_vp, vpenum, &ivd, &in_view);
            if (FAILED(hr_iv) || !in_view) {
                // Some DXGI desktop textures lack VideoProcessor bind flags; copy VRAM->VRAM once
                if (!vp_in_tex) {
                    D3D11_TEXTURE2D_DESC d{};
                    nv_src->GetDesc(&d);
                    d.Usage = D3D11_USAGE_DEFAULT;
                    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                    d.CPUAccessFlags = 0;
                    d.MiscFlags = 0;
                    if (FAILED(dev->CreateTexture2D(&d, nullptr, &vp_in_tex)) || !vp_in_tex) {
                        return false;
                    }
                }
                ctx->CopyResource(vp_in_tex, nv_src);
                hr_iv = vdev->CreateVideoProcessorInputView(vp_in_tex, vpenum, &ivd, &in_view);
                if (FAILED(hr_iv) || !in_view) {
                    std::fprintf(stderr, "CreateVideoProcessorInputView failed: 0x%08lx\n", static_cast<unsigned long>(hr_iv));
                    return false;
                }
            }
            D3D11_VIDEO_PROCESSOR_STREAM stream{};
            stream.Enable = TRUE;
            stream.pInputSurface = in_view;
            HRESULT hr = vctx->VideoProcessorBlt(vproc, vp_out_view, 0, 1, &stream);
            in_view->Release();
            if (FAILED(hr)) {
                std::fprintf(stderr, "VideoProcessorBlt failed: 0x%08lx\n", static_cast<unsigned long>(hr));
                return false;
            }
            return true;
        }
        if (enc_fmt == DXGI_FORMAT_NV12) {
            return false;
        }
        ctx->CopyResource(enc_tex, nv_src);
        return true;
    }
};

bool parse_strict_int(const std::string& s, int& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    errno = 0;
    long v = std::strtol(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != '\0') return false;
    if (v < (std::numeric_limits<int>::min)() || v > (std::numeric_limits<int>::max)()) return false;
    out = static_cast<int>(v);
    return true;
}

bool parse_strict_double(const std::string& s, double& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    errno = 0;
    double v = std::strtod(s.c_str(), &end);
    if (errno != 0 || end == s.c_str() || *end != '\0' || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool parse_args(int argc, char** argv, Config& cfg) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&](std::string& out) -> bool {
            if (i + 1 >= argc) return false;
            out = argv[++i];
            return true;
        };
        std::string v;
        if (a == "--version") {
            cfg.show_version = true;
        } else if (a == "--probe") {
            cfg.probe = true;
        } else if (a == "--self-test") {
            cfg.self_test = true;
        } else if (a == "--dry-run") {
            cfg.dry_run = true;
        } else if (a == "--host" && next(v)) {
            cfg.host = v;
        } else if (a == "--port" && next(v)) {
            if (!parse_strict_int(v, cfg.port)) return false;
        } else if (a == "--width" && next(v)) {
            if (!parse_strict_int(v, cfg.width)) return false;
        } else if (a == "--height" && next(v)) {
            if (!parse_strict_int(v, cfg.height)) return false;
        } else if (a == "--fps" && next(v)) {
            if (!parse_strict_int(v, cfg.fps)) return false;
        } else if (a == "--bitrate" && next(v)) {
            if (!parse_strict_int(v, cfg.bitrate)) return false;
        } else if (a == "--gop" && next(v)) {
            if (!parse_strict_int(v, cfg.gop)) return false;
        } else if (a == "--max-fps" && next(v)) {
            if (!parse_strict_int(v, cfg.max_fps)) return false;
        } else if (a == "--idr-refresh-sec" && next(v)) {
            if (!parse_strict_double(v, cfg.idr_refresh_sec)) return false;
        } else if (a == "--reconnect-sec" && next(v)) {
            if (!parse_strict_double(v, cfg.reconnect_sec)) return false;
        } else if (a == "--access-lost-sec" && next(v)) {
            if (!parse_strict_double(v, cfg.access_lost_sec)) return false;
        } else if (a == "--output" && next(v)) {
            if (!parse_strict_int(v, cfg.output_idx)) return false;
        } else if (a == "--duration" && next(v)) {
            if (!parse_strict_double(v, cfg.duration_sec)) return false;
        } else if (a == "--nvenc-api" && next(v)) {
            unsigned major = 0, minor = 0;
            char extra = 0;
            if (std::sscanf(v.c_str(), "%u.%u%c", &major, &minor, &extra) != 2 ||
                major < 1 || major > 255 || minor > 15) {
                std::fprintf(stderr, "invalid --nvenc-api (expected MAJOR.MINOR, e.g. 13.0)\n");
                return false;
            }
            cfg.nvenc_api_cap = (major << 4) | minor;
        } else {
            std::fprintf(stderr, "Unknown or incomplete argument: %s\n", a.c_str());
            return false;
        }
    }
    if (cfg.max_fps < 0) cfg.max_fps = cfg.fps; // default cap: the requested frame rate
    return cfg.port >= 1 && cfg.port <= 65535 &&
           (cfg.max_fps == 0 || (cfg.max_fps >= 15 && cfg.max_fps <= 240)) &&
           cfg.idr_refresh_sec >= 0.0 && cfg.idr_refresh_sec <= 3600.0 &&
           cfg.reconnect_sec >= 0.0 && cfg.reconnect_sec <= 300.0 &&
           cfg.access_lost_sec >= 1.0 && cfg.access_lost_sec <= 600.0 &&
           cfg.width >= 320 && cfg.width <= 3840 && (cfg.width % 2) == 0 &&
           cfg.height >= 240 && cfg.height <= 2160 && (cfg.height % 2) == 0 &&
           cfg.fps >= 15 && cfg.fps <= 240 &&
           cfg.bitrate >= 500000 && cfg.bitrate <= 100000000 &&
           cfg.gop >= 1 && cfg.gop <= 600 &&
           cfg.output_idx >= 0 && cfg.output_idx <= 16 &&
           cfg.duration_sec >= 0.0;
}

// Non-blocking connect bounded by timeout_ms so a dead USB/RNDIS link never hangs.
SOCKET connect_tcp(const Config& cfg, long timeout_ms) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    std::string port_str = std::to_string(cfg.port);
    if (getaddrinfo(cfg.host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        std::fprintf(stderr, "getaddrinfo(%s:%d) failed\n", cfg.host.c_str(), cfg.port);
        return INVALID_SOCKET;
    }
    SOCKET sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    bool connected = false;
    if (sock != INVALID_SOCKET) {
        u_long nb = 1;
        ioctlsocket(sock, FIONBIO, &nb);
        int crc = connect(sock, res->ai_addr, static_cast<int>(res->ai_addrlen));
        if (crc == 0) {
            connected = true;
        } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set wfds, efds;
            FD_ZERO(&wfds); FD_ZERO(&efds);
            FD_SET(sock, &wfds); FD_SET(sock, &efds);
            timeval tv{};
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            if (select(0, nullptr, &wfds, &efds, &tv) > 0 && FD_ISSET(sock, &wfds)) {
                int so_err = 0;
                int so_len = sizeof(so_err);
                if (getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &so_len) == 0 && so_err == 0) {
                    connected = true;
                }
            }
        }
        nb = 0;
        ioctlsocket(sock, FIONBIO, &nb);
    }
    freeaddrinfo(res);
    if (!connected) {
        if (sock != INVALID_SOCKET) closesocket(sock);
        return INVALID_SOCKET;
    }
    int one = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
    DWORD rw_timeout_ms = 5000;
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&rw_timeout_ms), sizeof(rw_timeout_ms));
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rw_timeout_ms), sizeof(rw_timeout_ms));
    return sock;
}

// Drain the receiver's back-channel without blocking. Returns false when the
// peer closed the connection or the socket failed.
bool poll_backchannel(SOCKET s, v0_bc_parser_t& parser, v0_idr_policy_t& idr) {
    for (;;) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(s, &rfds);
        timeval tv{};
        int sr = select(0, &rfds, nullptr, nullptr, &tv);
        if (sr == SOCKET_ERROR) return false;
        if (sr == 0) return true;
        uint8_t buf[256];
        int r = recv(s, reinterpret_cast<char*>(buf), static_cast<int>(sizeof(buf)), 0);
        if (r == 0) return false;
        if (r < 0) return WSAGetLastError() == WSAEWOULDBLOCK;
        const unsigned before_hello = parser.hello_version;
        if (v0_bc_feed(&parser, buf, static_cast<size_t>(r)) > 0) {
            v0_idr_on_request(&idr);
        }
        if (parser.hello_version && !before_hello) {
            v0_idr_on_hello(&idr);
            std::printf("LINK backchannel=%u\n", parser.hello_version);
            std::fflush(stdout);
        }
    }
}

// Sleep in short slices so a stop request is honoured promptly.
void sleep_cancellable(DWORD ms) {
    while (ms > 0 && !g_stop.load(std::memory_order_relaxed)) {
        DWORD step = ms < 50 ? ms : 50;
        Sleep(step);
        ms -= step;
    }
}

// Reconnect for up to cfg.reconnect_sec. Returns INVALID_SOCKET on give-up/stop.
SOCKET reconnect_tcp(const Config& cfg) {
    using clock = std::chrono::steady_clock;
    const auto deadline = clock::now() + std::chrono::milliseconds(static_cast<long long>(cfg.reconnect_sec * 1000.0));
    unsigned attempt = 0;
    std::printf("LINK state=reconnecting window_s=%.1f\n", cfg.reconnect_sec);
    std::fflush(stdout);
    while (!g_stop.load(std::memory_order_relaxed) && clock::now() < deadline) {
        attempt++;
        SOCKET s = connect_tcp(cfg, 1000);
        if (s != INVALID_SOCKET) {
            std::printf("LINK state=connected attempts=%u\n", attempt);
            std::fflush(stdout);
            return s;
        }
        sleep_cancellable(250);
    }
    return INVALID_SOCKET;
}

uint64_t mono_us() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

} // namespace

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::signal(SIGINT, on_sig);
    std::signal(SIGTERM, on_sig);
    SetConsoleCtrlHandler(on_ctrl, TRUE);

    Config cfg;
    if (!parse_args(argc, argv, cfg)) {
        return 2;
    }
    if (cfg.show_version) {
        // Fixed version string (no build date/time) so builds are reproducible.
        std::printf("n3_dxgi_nvenc " N3_SENDER_VERSION " (max_res=3840x2160, link_proto=%d, nvenc_api=%u.%u, nvenc_min=%u.%u)\n",
                    V0_BC_VERSION, static_cast<unsigned>(NVENCAPI_MAJOR_VERSION),
                    static_cast<unsigned>(NVENCAPI_MINOR_VERSION), N3_NVENC_MIN_MAJOR, N3_NVENC_MIN_MINOR);
        std::fflush(stdout);
        return 0;
    }

    DxgiNvenc pipe;
    if (!pipe.init_dxgi(cfg) || !pipe.init_nvenc(cfg)) {
        return 3;
    }

    if (cfg.probe) {
        std::printf("PROBE_OK src=%ux%u mode=%s fmt=%s nvenc_api=%u.%u driver_max=%u.%u\n",
                    pipe.src_w, pipe.src_h,
                    pipe.dual_adapter ? "optimus_dual" : "dgpu_zerocopy",
                    pipe.nv_fmt == NV_ENC_BUFFER_FORMAT_NV12 ? "NV12_VP" : "BGRA_DIRECT",
                    pipe.nv_major, pipe.nv_minor, pipe.drv_major, pipe.drv_minor);
        std::fflush(stdout);
        return 0;
    }

    if (cfg.self_test) {
        // Create a synthetic 1920x1080 BGRA D3D11 texture on GPU, convert via VideoProcessor,
        // and encode 60 frames with NVENC ULL to verify zero-copy GPU encode end-to-end.
        D3D11_TEXTURE2D_DESC sd{};
        sd.Width = static_cast<UINT>(cfg.width);
        sd.Height = static_cast<UINT>(cfg.height);
        sd.MipLevels = 1;
        sd.ArraySize = 1;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_DEFAULT;
        sd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ID3D11Texture2D* syn_tex = nullptr;
        if (FAILED(pipe.dev->CreateTexture2D(&sd, nullptr, &syn_tex)) || !syn_tex) {
            std::fprintf(stderr, "self-test CreateTexture2D failed\n");
            return 6;
        }
        using clock = std::chrono::steady_clock;
        auto t0 = clock::now();
        int ok_frames = 0;
        int idrs = 0;
        uint32_t first_len = 0;
        bool has_aud = false;
        for (int i = 0; i < 60; ++i) {
            if (!pipe.convert_to_enc_tex(syn_tex)) {
                std::fprintf(stderr, "self-test convert_to_enc_tex failed\n");
                syn_tex->Release();
                return 6;
            }
            NV_ENC_MAP_INPUT_RESOURCE mr{};
            mr.version = pipe.ver(NV_ENC_MAP_INPUT_RESOURCE_VER);
            mr.registeredResource = pipe.reg_res;
            if (pipe.nv.nvEncMapInputResource(pipe.enc, &mr) != NV_ENC_SUCCESS) return 6;
            NV_ENC_PIC_PARAMS pic{};
            pic.version = pipe.ver(NV_ENC_PIC_PARAMS_VER);
            pic.inputWidth = static_cast<uint32_t>(cfg.width);
            pic.inputHeight = static_cast<uint32_t>(cfg.height);
            pic.inputBuffer = mr.mappedResource;
            pic.bufferFmt = mr.mappedBufferFmt;
            pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
            pic.outputBitstream = pipe.bitstream;
            pic.inputTimeStamp = static_cast<uint64_t>(i);
            if (i == 0) pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
            NVENCSTATUS st = pipe.nv.nvEncEncodePicture(pipe.enc, &pic);
            pipe.nv.nvEncUnmapInputResource(pipe.enc, mr.mappedResource);
            if (st != NV_ENC_SUCCESS) return 6;
            NV_ENC_LOCK_BITSTREAM lb{};
            lb.version = pipe.ver(NV_ENC_LOCK_BITSTREAM_VER);
            lb.outputBitstream = pipe.bitstream;
            if (pipe.nv.nvEncLockBitstream(pipe.enc, &lb) != NV_ENC_SUCCESS) return 6;
            if (i == 0) {
                first_len = lb.bitstreamSizeInBytes;
                const auto* p = static_cast<const uint8_t*>(lb.bitstreamBufferPtr);
                has_aud = (first_len >= 5 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1 && p[4] == 9);
            }
            if (lb.pictureType == NV_ENC_PIC_TYPE_IDR) idrs++;
            pipe.nv.nvEncUnlockBitstream(pipe.enc, pipe.bitstream);
            ok_frames++;
        }
        double total_ms = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
        syn_tex->Release();
        std::printf("SELF_TEST_OK frames=%d idr=%d first_au=%uB aud=%d avg_enc_ms=%.2f fmt=%s nvenc_api=%u.%u\n",
                    ok_frames, idrs, first_len, has_aud ? 1 : 0, total_ms / ok_frames,
                    pipe.nv_fmt == NV_ENC_BUFFER_FORMAT_NV12 ? "NV12_VP" : "BGRA_DIRECT",
                    pipe.nv_major, pipe.nv_minor);
        return 0;
    }

    SOCKET sock = INVALID_SOCKET;
    WSADATA wsa{};
    bool wsa_up = false;
    if (!cfg.dry_run) {
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            std::fprintf(stderr, "WSAStartup failed\n");
            return 4;
        }
        wsa_up = true;
        sock = connect_tcp(cfg, 5000);
        if (sock == INVALID_SOCKET) {
            std::fprintf(stderr, "TCP connect(%s:%d) failed or timed out: %d\n", cfg.host.c_str(), cfg.port, WSAGetLastError());
            WSACleanup();
            return 5;
        }
    }

    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    auto win_t0 = t0;
    uint64_t frames = 0;
    uint64_t idrs = 0;
    uint64_t win_frames = 0;
    uint64_t win_bytes = 0;
    uint64_t reconnects = 0;
    bool have_frame = false;   // enc_tex holds a converted desktop picture
    bool fresh = false;        // a capture newer than the last encode is waiting
    int exit_code = 0;
    const int enc_fps = (cfg.max_fps > 0 && cfg.max_fps < cfg.fps) ? cfg.max_fps : cfg.fps;
    // Static desktop: re-send the last picture at the encode rate so the
    // receiver's dead-link timer never fires.
    const uint64_t idle_us = 1000000ULL / static_cast<uint64_t>(enc_fps);
    const UINT idle_timeout_ms = static_cast<UINT>(1000 / enc_fps);
    uint64_t last_encode_us = 0;

    v0_pace_t pace;
    v0_pace_init(&pace, cfg.max_fps);
    v0_idr_policy_t idr;
    v0_idr_init(&idr, static_cast<uint32_t>(cfg.gop), static_cast<uint32_t>(cfg.idr_refresh_sec * enc_fps));
    v0_bc_parser_t bc;
    v0_bc_parser_init(&bc);
    v0_oversize_t oversize;
    v0_oversize_init(&oversize);
    v0_ratelog_t oversize_log;
    v0_ratelog_init(&oversize_log);
    bool link_down = false;
    bool dupl_lost = false;
    uint64_t lost_since_us = 0;
    uint64_t next_retry_us = 0;
    uint64_t retry_ms = 100;

    while (!g_stop.load(std::memory_order_relaxed)) {
        if (cfg.duration_sec > 0.0) {
            double elapsed = std::chrono::duration<double>(clock::now() - t0).count();
            if (elapsed >= cfg.duration_sec) break;
        }

        if (sock != INVALID_SOCKET && !link_down && !poll_backchannel(sock, bc, idr)) {
            std::fprintf(stderr, "Receiver closed the connection\n");
            std::fflush(stderr);
            link_down = true;
        }
        if (link_down) {
            if (sock != INVALID_SOCKET) {
                closesocket(sock);
                sock = INVALID_SOCKET;
            }
            if (cfg.reconnect_sec <= 0.0) {
                exit_code = 7;
                break;
            }
            sock = reconnect_tcp(cfg);
            if (sock == INVALID_SOCKET) {
                if (!g_stop.load(std::memory_order_relaxed)) {
                    std::fprintf(stderr, "TCP reconnect window (%.1f s) expired\n", cfg.reconnect_sec);
                    exit_code = 7;
                }
                break;
            }
            reconnects++;
            link_down = false;
            v0_bc_parser_init(&bc);
            v0_idr_on_connect(&idr);       // the new session starts with an IDR
            if (have_frame) fresh = true;  // send the current picture right away
            continue;
        }

        uint64_t now = mono_us();
        bool encode_now = false;
        if (dupl_lost) {
            if (now >= next_retry_us) {
                if (pipe.reacquire_duplication(cfg)) {
                    dupl_lost = false;
                    std::fprintf(stderr, "DXGI output duplication re-acquired after %.1f s\n",
                                 static_cast<double>(now - lost_since_us) / 1e6);
                    std::fflush(stderr);
                    continue;
                }
                if (static_cast<double>(now - lost_since_us) >= cfg.access_lost_sec * 1e6) {
                    std::fprintf(stderr, "Failed to re-acquire DXGI output duplication within %.0f s\n", cfg.access_lost_sec);
                    exit_code = 6;
                    break;
                }
                retry_ms = std::min<uint64_t>(retry_ms * 2, 1000);
                next_retry_us = now + retry_ms * 1000ULL;
            }
            if (!have_frame || now - last_encode_us < idle_us) {
                sleep_cancellable(5);
                continue;
            }
            encode_now = true; // keepalive with the last picture
        } else if (fresh && v0_pace_ready(&pace, now)) {
            encode_now = true;
        } else {
            const UINT timeout = fresh ? v0_pace_wait_ms(&pace, now) : idle_timeout_ms;
            DXGI_OUTDUPL_FRAME_INFO fi{};
            IDXGIResource* desk_res = nullptr;
            HRESULT hr = pipe.dupl->AcquireNextFrame(timeout, &fi, &desk_res);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
                if (!have_frame) continue;
                now = mono_us();
                encode_now = v0_pace_ready(&pace, now) && (fresh || now - last_encode_us >= idle_us);
                if (!encode_now) continue;
            } else if (hr == DXGI_ERROR_ACCESS_LOST) {
                std::fprintf(stderr, "DXGI_ERROR_ACCESS_LOST (fullscreen/mode change/secure desktop) - re-acquiring for up to %.0f s...\n",
                             cfg.access_lost_sec);
                std::fflush(stderr);
                dupl_lost = true;
                lost_since_us = now;
                retry_ms = 100;
                next_retry_us = now + retry_ms * 1000ULL;
                continue;
            } else if (FAILED(hr)) {
                std::fprintf(stderr, "AcquireNextFrame failed: 0x%08lx\n", static_cast<unsigned long>(hr));
                exit_code = 6;
                break;
            } else {
                pipe.update_pointer(fi);
                if (desk_res) {
                    ID3D11Texture2D* desk_tex = nullptr;
                    if (SUCCEEDED(desk_res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&desk_tex))) && desk_tex) {
                        if (pipe.convert_to_enc_tex(desk_tex)) {
                            have_frame = true;
                            fresh = true; // newest capture replaces any held one
                        }
                        desk_tex->Release();
                    }
                    desk_res->Release();
                }
                pipe.dupl->ReleaseFrame();
                if (!have_frame) continue;
                now = mono_us();
                // Over the --max-fps cap: hold this picture; a newer capture
                // replaces it, else it is encoded once the interval elapses.
                encode_now = v0_pace_ready(&pace, now);
                if (!encode_now) continue;
            }
        }
        if (!encode_now) continue;
        const uint64_t decided_us = now; // paces on this: the encode below takes milliseconds

        NV_ENC_MAP_INPUT_RESOURCE mr{};
        mr.version = pipe.ver(NV_ENC_MAP_INPUT_RESOURCE_VER);
        mr.registeredResource = pipe.reg_res;
        if (pipe.nv.nvEncMapInputResource(pipe.enc, &mr) != NV_ENC_SUCCESS) {
            std::fprintf(stderr, "nvEncMapInputResource failed\n");
            exit_code = 6;
            break;
        }

        const bool force_idr = v0_idr_should_force(&idr) != 0;
        NV_ENC_PIC_PARAMS pic{};
        pic.version = pipe.ver(NV_ENC_PIC_PARAMS_VER);
        pic.inputWidth = static_cast<uint32_t>(cfg.width);
        pic.inputHeight = static_cast<uint32_t>(cfg.height);
        pic.inputBuffer = mr.mappedResource;
        pic.bufferFmt = mr.mappedBufferFmt;
        pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        pic.outputBitstream = pipe.bitstream;
        pic.inputTimeStamp = frames;
        if (force_idr) {
            pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        }

        NVENCSTATUS st = pipe.nv.nvEncEncodePicture(pipe.enc, &pic);
        pipe.nv.nvEncUnmapInputResource(pipe.enc, mr.mappedResource);
        if (st != NV_ENC_SUCCESS) {
            std::fprintf(stderr, "nvEncEncodePicture failed: %d\n", static_cast<int>(st));
            exit_code = 6;
            break;
        }

        NV_ENC_LOCK_BITSTREAM lb{};
        lb.version = pipe.ver(NV_ENC_LOCK_BITSTREAM_VER);
        lb.outputBitstream = pipe.bitstream;
        if (pipe.nv.nvEncLockBitstream(pipe.enc, &lb) != NV_ENC_SUCCESS) {
            std::fprintf(stderr, "nvEncLockBitstream failed\n");
            exit_code = 6;
            break;
        }

        const uint32_t au_len = lb.bitstreamSizeInBytes;
        const bool is_idr = (lb.pictureType == NV_ENC_PIC_TYPE_IDR);
        double send_ms = 0.0;
        bool send_ok = true;

        // The receiver cannot decode an AU above V0_MAX_AU_BYTES (it would only
        // drain it): never put one on the link. The receiver then misses this
        // frame, so the next one is a forced IDR, encoded at a raised QP floor so
        // it fits; the floor relaxes again after a clean stretch (v0_link.h).
        int floor_changed = 0;
        const bool fits = v0_oversize_check(&oversize, au_len, &floor_changed) != 0;
        if (!fits) {
            pipe.nv.nvEncUnlockBitstream(pipe.enc, pipe.bitstream);
            v0_pace_mark(&pace, decided_us);
            last_encode_us = mono_us();
            v0_idr_on_encoded(&idr, force_idr ? 1 : 0, is_idr ? 1 : 0);
            v0_idr_on_request(&idr); // recovery IDR on the next frame
            fresh = true;            // re-encode this picture at the next pace slot
            const bool qp_ok = floor_changed ? pipe.set_qp_floor(oversize.qp_floor) : true;
            if (v0_ratelog_ok(&oversize_log, mono_us(), 1000000ULL)) {
                std::fprintf(stderr, "Skipped %s AU of %u bytes (limit %u); next frame is an IDR at min QP %d%s (%u more since the last warning)\n",
                             is_idr ? "IDR" : "P", au_len, V0_MAX_AU_BYTES, oversize.qp_floor,
                             qp_ok ? "" : " [QP reconfigure refused]", oversize_log.suppressed);
                std::fflush(stderr);
                oversize_log.suppressed = 0;
            }
            continue;
        }
        if (floor_changed && !pipe.set_qp_floor(oversize.qp_floor)) {
            std::fprintf(stderr, "QP floor relax to %d refused by the encoder\n", oversize.qp_floor);
            std::fflush(stderr);
        }

        if (sock != INVALID_SOCKET && au_len > 0) {
            uint8_t hdr[4] = {
                static_cast<uint8_t>(au_len & 0xFFu),
                static_cast<uint8_t>((au_len >> 8) & 0xFFu),
                static_cast<uint8_t>((au_len >> 16) & 0xFFu),
                static_cast<uint8_t>((au_len >> 24) & 0xFFu),
            };
            auto ts0 = clock::now();
            send_ok = send_frame(sock, hdr, static_cast<const uint8_t*>(lb.bitstreamBufferPtr), au_len);
            send_ms = std::chrono::duration<double, std::milli>(clock::now() - ts0).count();
        }
        pipe.nv.nvEncUnlockBitstream(pipe.enc, pipe.bitstream);
        if (!send_ok) {
            if (g_stop.load(std::memory_order_relaxed)) break;
            std::fprintf(stderr, "TCP send failed\n");
            std::fflush(stderr);
            link_down = true; // reconnect (bounded by --reconnect-sec) on the next pass
            continue;
        }

        v0_pace_mark(&pace, decided_us);
        last_encode_us = mono_us();
        fresh = false;
        v0_idr_on_encoded(&idr, force_idr ? 1 : 0, is_idr ? 1 : 0);

        frames++;
        if (is_idr) idrs++;
        win_frames++;
        win_bytes += au_len;

        auto tnow = clock::now();
        double dt = std::chrono::duration<double>(tnow - win_t0).count();
        if (dt >= 0.5 || frames == 1) {
            double fps_now = dt > 0.0 ? static_cast<double>(win_frames) / dt : 0.0;
            double mbps = dt > 0.0 ? (static_cast<double>(win_bytes) * 8.0) / (dt * 1e6) : 0.0;
            std::printf("STATS frames=%llu idr=%llu fps=%.1f mbps=%.2f send_ms=%.2f au=%u reconnects=%llu idr_req=%u\n",
                        static_cast<unsigned long long>(frames),
                        static_cast<unsigned long long>(idrs),
                        fps_now, mbps, send_ms, au_len,
                        static_cast<unsigned long long>(reconnects),
                        bc.idr_requests);
            std::fflush(stdout);
            win_t0 = tnow;
            win_frames = 0;
            win_bytes = 0;
        }
    }

    if (sock != INVALID_SOCKET) closesocket(sock);
    if (wsa_up) WSACleanup();
    return exit_code;
}
