#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# s2_rf_switch.sh — 100% On-Device Volatile Analog RF Setup & Stock Revert
#
# Runs completely standalone inside DJI Goggles 3 (e3t_zv902) or Goggles N3 (e3t_zv300)
# with ZERO PC/USB host required and ZERO writes to /vendor or /system.
#
# Usage (on goggles):
#   /system/bin/sh /data/local/tmp/odji/s2_rf_switch.sh setup
#   /system/bin/sh /data/local/tmp/odji/s2_rf_switch.sh revert
#   /system/bin/sh /data/local/tmp/odji/s2_rf_switch.sh status
#
# Writes live popup progress to /data/local/tmp/odji/rf-popup.txt (STATE|PCT|LINE1|LINE2)
# which mod_sdr_view.so renders as a centered modal overlay inside dji_glasses.
#
# STRICTLY RECEIVE ONLY. 100% volatile RAM only — cancelling out or rebooting
# the goggles completely clears the analog image and restores stock DJI O4 RF.

ODJI_DIR="/data/local/tmp/odji"
ANALOG_HOME="/data/dji/analog"
VENDOR_ODJI="/vendor/odji"
CUR_CTX="$(cat /proc/self/attr/current 2>/dev/null || true)"
case "$CUR_CTX" in
    *":su:"*)
        # In u:r:su:s0 (PC App / ADB shell), execute from /data/dji/analog (su is denied execute_no_trans on vendor_file)
        if [ -x "$ANALOG_HOME/die_probe" ]; then
            DIE_PROBE="$ANALOG_HOME/die_probe"
        else
            DIE_PROBE="/data/local/tmp/die_probe"
        fi
        if [ -x "$ANALOG_HOME/s2_usb3_ctl" ]; then
            USB3_CTL="$ANALOG_HOME/s2_usb3_ctl"
        else
            USB3_CTL="/data/local/tmp/s2_usb3_ctl"
        fi
        LK_LOADER="$ANALOG_HOME/n3_lk_load"
        ;;
    *)
        # After a power-on the menu's scripts may execute /vendor files but not /data.
        LK_LOADER="/vendor/odji_n3_lk_load"
        if [ -x "/vendor/odji_die_probe" ]; then
            DIE_PROBE="/vendor/odji_die_probe"
        elif [ -x "$VENDOR_ODJI/die_probe" ]; then
            DIE_PROBE="$VENDOR_ODJI/die_probe"
        elif [ -x "$ANALOG_HOME/die_probe" ]; then
            DIE_PROBE="$ANALOG_HOME/die_probe"
        else
            DIE_PROBE="/data/local/tmp/die_probe"
        fi
        if [ -x "/vendor/odji_s2_usb3_ctl" ]; then
            USB3_CTL="/vendor/odji_s2_usb3_ctl"
        elif [ -x "$VENDOR_ODJI/s2_usb3_ctl" ]; then
            USB3_CTL="$VENDOR_ODJI/s2_usb3_ctl"
        elif [ -x "$ANALOG_HOME/s2_usb3_ctl" ]; then
            USB3_CTL="$ANALOG_HOME/s2_usb3_ctl"
        else
            USB3_CTL="/data/local/tmp/s2_usb3_ctl"
        fi
        ;;
esac
POPUP_FILE="/data/local/tmp/odji/rf-popup.txt"
POPUP_TMP="/data/local/tmp/odji/rf-popup.tmp"
UART_LOG="/data/local/tmp/odji/lk-uart.log"
LOCK_DIR="/data/local/tmp/odji/rf-switch.lock"
LOG_FILE="$ODJI_DIR/rf-switch.log"

UART_PID=""
LOCK_HELD=0
RF_SETUP_DIRTY=0

mkdir -p "$ODJI_DIR" 2>/dev/null || true

# Epoch seconds with milliseconds in TS. EPOCHREALTIME is a shell builtin (no
# fork); without it the stamp has whole seconds.
now_ts() {
    TS="${EPOCHREALTIME:-}"
    if [ -n "$TS" ]; then TS="${TS%???}"; else TS="$(date +%s 2>/dev/null)"; fi
}

# The log file carries the time; stdout does not, because the PC app and the
# launcher look for the bare text.
log_msg() {
    now_ts
    printf '[rf-switch] %s %s\n' "$TS" "$1" >> "$LOG_FILE" 2>/dev/null || true
    printf '[rf-switch] %s\n' "$1"
}

popup_set() {
    # $1=STATE (SETUP|REVERT|DONE|ERROR) $2=PCT $3=LINE1 $4=LINE2
    printf '%s|%s|%s|%s\n' "$1" "$2" "$3" "$4" > "$POPUP_TMP" 2>/dev/null || return 0
    mv -f "$POPUP_TMP" "$POPUP_FILE" 2>/dev/null || true
}

popup_clear() {
    rm -f "$POPUP_FILE" "$POPUP_TMP" 2>/dev/null || true
}

stop_uart_reader() {
    if [ -n "$UART_PID" ]; then
        kill "$UART_PID" 2>/dev/null || true
        wait "$UART_PID" 2>/dev/null || true
        UART_PID=""
    fi
}

cleanup_all() {
    stop_uart_reader
    if [ "$LOCK_HELD" -eq 1 ]; then
        rm -rf "$LOCK_DIR" 2>/dev/null || true
        LOCK_HELD=0
    fi
}

on_interrupt() {
    trap '' INT TERM
    stop_uart_reader
    if [ "$RF_SETUP_DIRTY" -eq 1 ]; then
        RF_SETUP_DIRTY=0
        log_msg "interrupted during RF setup -> auto-reverting Sparrow2 to stock"
        popup_set "ERROR" "0" "ANALOG RF SETUP INTERRUPTED" "AUTO-REVERTING TO STOCK DIGITAL RF..."
        do_hw_revert || true
        popup_clear
    fi
    cleanup_all
    exit 130
}

# Strict key=value parser for optional hex-only .conf files (never executes shell code)
# A value is 1 to 8 hex digits with an optional 0x, the rule lk_hex_value() in
# n3_lk_load.h applies: "x", "12x4" or a 9-digit value never reaches an LK command.
is_hex_token() {
    rest="${1#0[xX]}"
    case "$rest" in
        ""|*[![:xdigit:]]*) return 1 ;;
    esac
    [ "${#rest}" -le 8 ]
}

load_hex_conf() {
    conf_file="$1"
    [ -f "$conf_file" ] || return 1
    while IFS= read -r line || [ -n "$line" ]; do
        line="${line%%#*}"
        line="$(printf '%s' "$line" | tr -d '\r' | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
        [ -z "$line" ] && continue
        case "$line" in
            *=*) ;;
            *) continue ;;
        esac
        key="${line%%=*}"
        val="${line#*=}"
        val="${val#\"}"
        val="${val%\"}"
        val="${val#\'}"
        val="${val%\'}"
        is_hex_token "$val" || continue
        case "$key" in
            SEIZE_ADDR)     SEIZE_ADDR="$val" ;;
            SEIZE_ORIG)     SEIZE_ORIG="$val" ;;
            SEIZE_PATCH)    SEIZE_PATCH="$val" ;;
            CP_HOOK_LOAD)   CP_HOOK_LOAD="$val" ;;
            CP_PATCH_ADDR1) CP_PATCH_ADDR1="$val" ;;
            CP_ORIG_WORD1)  CP_ORIG_WORD1="$val" ;;
            CP_PATCH_WORD1) CP_PATCH_WORD1="$val" ;;
            CP_PATCH_ADDR2) CP_PATCH_ADDR2="$val" ;;
            CP_ORIG_WORD2)  CP_ORIG_WORD2="$val" ;;
            CP_PATCH_WORD2) CP_PATCH_WORD2="$val" ;;
        esac
    done < "$conf_file"
    return 0
}

trap 'cleanup_all' EXIT
trap 'on_interrupt' INT TERM

# Lock owner files are written whole (tmp + rename), so a reader never sees an
# empty or partial pid. boot_id tells a lock left by a previous boot from a live
# one. A lock with no pid yet is busy for 30 s (the owner is between mkdir and
# rename), then stale (audit P0-8).
lock_take() {
    mkdir "$LOCK_DIR" 2>/dev/null || return 1
    cat /proc/sys/kernel/random/boot_id > "$LOCK_DIR/boot_id.tmp" 2>/dev/null &&
        mv -f "$LOCK_DIR/boot_id.tmp" "$LOCK_DIR/boot_id"
    echo "$$" > "$LOCK_DIR/pid.tmp" && mv -f "$LOCK_DIR/pid.tmp" "$LOCK_DIR/pid"
    LOCK_HELD=1
    return 0
}

lock_is_stale() {
    ob="$(cat "$LOCK_DIR/boot_id" 2>/dev/null || true)"
    op="$(cat "$LOCK_DIR/pid" 2>/dev/null || true)"
    [ -d "$LOCK_DIR" ] || return 1
    [ -n "$ob" ] && [ "$ob" != "$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)" ] && return 0
    if [ -n "$op" ]; then
        # su may not signal a start_dji_system process, but then it is alive.
        why="$(kill -0 "$op" 2>&1)" && return 1
        case "$why" in *denied*|*permitted*) return 1 ;; esac
        return 0
    fi
    age=$(( $(date +%s) - $(stat -c %Y "$LOCK_DIR" 2>/dev/null || date +%s) ))
    [ "$age" -ge 30 ]
}

acquire_lock() {
    lock_take && return 0
    if lock_is_stale; then
        rm -rf "$LOCK_DIR" 2>/dev/null || true
        lock_take && return 0
    fi
    log_msg "another rf-switch operation is already running (pid=$(cat "$LOCK_DIR/pid" 2>/dev/null))"
    return 1
}

log_warn() {
    now_ts
    printf '[rf-switch] %s %s\n' "$TS" "$1" >> "$LOG_FILE" 2>/dev/null || true
    printf '[rf-switch] %s\n' "$1" >&2
}

# Waits for an observable condition poll in short steps, up to the maximum the
# old fixed sleep allowed (audit P1-1); toybox sleep on N3 takes fractions.
POLL_STEP_MS=100
poll_nap() {
    sleep 0.1
}

# One sysfs scan: print the /dev/bus/usb node of $1:$2 if it is enumerated.
usb_node() {
    for d in /sys/bus/usb/devices/*; do
        [ -f "$d/idVendor" ] || continue
        v="$(cat "$d/idVendor" 2>/dev/null || true)"
        p="$(cat "$d/idProduct" 2>/dev/null || true)"
        if [ "$v" = "$1" ] && [ "$p" = "$2" ]; then
            b="$(cat "$d/busnum" 2>/dev/null || true)"
            a="$(cat "$d/devnum" 2>/dev/null || true)"
            if [ -n "$b" ] && [ -n "$a" ]; then
                printf '/dev/bus/usb/%03d/%03d\n' "$b" "$a"
                return 0
            fi
        fi
    done
    return 1
}

# Wait up to $3 ms for $1:$2 to enumerate (0: look once, quietly).
find_usb_devnode() {
    waited=0
    while :; do
        usb_node "$1" "$2" && return 0
        [ "$waited" -lt "$3" ] || break
        poll_nap
        waited=$((waited + POLL_STEP_MS))
    done
    [ "$3" -eq 0 ] || log_warn "timeout: USB $1:$2 not enumerated after $3 ms"
    return 1
}

# Wait up to $3 ms for $1:$2 to leave the bus. USB_WAITED_MS holds the time spent.
wait_usb_gone() {
    USB_WAITED_MS=0
    while usb_node "$1" "$2" >/dev/null; do
        if [ "$USB_WAITED_MS" -ge "$3" ]; then
            log_warn "timeout: USB $1:$2 still enumerated after $3 ms; continuing"
            return 1
        fi
        poll_nap
        USB_WAITED_MS=$((USB_WAITED_MS + POLL_STEP_MS))
    done
    return 0
}

# Which radio this script hooked: "<boot_id> <usb node>" of the AP that came up
# from our own bring-up. Every reset re-enumerates the radio under a new device
# number, so a marker that does not match says "not that radio any more". The
# xHCI controller restarts its numbering after a suspend, so a match can be
# accidental: a match only means a ping is worth sending, never that the hook is
# there. A ping to a stock radio costs its full USB timeout (~2.5-3 s).
HOOK_MARK="$ODJI_DIR/hook_live"
hook_mark_set() {
    echo "$(cat /proc/sys/kernel/random/boot_id 2>/dev/null) $1" > "$HOOK_MARK.tmp" 2>/dev/null &&
        mv -f "$HOOK_MARK.tmp" "$HOOK_MARK" 2>/dev/null
}
# Prints absent (no marker of this boot), match, or other (a different device).
hook_mark_state() {
    hb=""; hn=""
    read hb hn 2>/dev/null < "$HOOK_MARK"
    if [ -z "$hb" ] || [ -z "$hn" ] || [ "$hb" != "$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)" ]; then
        echo absent
    elif [ "$hn" = "$(usb_node 2ca3 1020)" ]; then
        echo match
    else
        echo other
    fi
}

# Wait for dji_sdrs_agent to finish claiming the hooked AP. init.svc goes
# "running" at fork, but sysfs shows the kernel driver "usbfs" on an interface
# once a process holds it, and the agent holds 4, 7, 8 and 9. Then allow
# AGENT_SETTLE more. If the claims never show (other interface numbers, sysfs not
# readable), this is the old fixed 3 s.
AGENT_IFACES="4 7 8 9"
AGENT_SETTLE=0.3
agent_claimed() {
    for d in /sys/bus/usb/devices/*; do
        [ "$(cat "$d/idVendor" 2>/dev/null)" = 2ca3 ] && [ "$(cat "$d/idProduct" 2>/dev/null)" = 1020 ] || continue
        for n in $AGENT_IFACES; do
            [ -e "$d/${d##*/}:1.$n/driver" ] || return 1
        done
        return 0
    done
    return 1
}
wait_agent_claimed() {
    waited=0
    while [ "$waited" -lt 3000 ]; do
        if agent_claimed; then
            log_msg "dji_sdrs_agent holds the hooked AP after $waited ms"
            sleep "$AGENT_SETTLE"
            return 0
        fi
        poll_nap
        waited=$((waited + POLL_STEP_MS))
    done
    log_warn "dji_sdrs_agent claims not seen after 3000 ms; continuing"
    return 1
}

# Wait up to $2 ms for init service $1 to be stopped (or never started).
wait_svc_stopped() {
    waited=0
    while :; do
        case "$(getprop "init.svc.$1" 2>/dev/null)" in
            stopped|"") return 0 ;;
        esac
        if [ "$waited" -ge "$2" ]; then
            log_warn "timeout: $1 not stopped after $2 ms; continuing"
            return 1
        fi
        poll_nap
        waited=$((waited + POLL_STEP_MS))
    done
}

# The rf-popup.txt modal is drawn only by mod_sdr_view.so inside a bound
# dji_glasses (no N3 component reads it), and setup/revert refuse to reset
# Sparrow2 under a bound UI. Hold a popup on screen only when someone can see it.
popup_dwell() {
    ui_bound || return 0
    usleep "$(($1 * 1000))" 2>/dev/null || sleep 1
}

pulse_gpio0_reset() {
    # Last check before the radio leaves the bus; every reset path goes through here (CLAUDE.md 2.6).
    if refuse_if_ui_bound gpio0-reset; then
        return 3
    fi
    if [ ! -e /sys/class/gpio/gpio0/value ]; then
        echo 0 > /sys/class/gpio/export 2>/dev/null || true
        echo out > /sys/class/gpio/gpio0/direction 2>/dev/null || true
    fi
    echo 0 > /sys/class/gpio/gpio0/value 2>/dev/null || return 1
    usleep 30000 2>/dev/null || sleep 1
    echo 1 > /sys/class/gpio/gpio0/value 2>/dev/null || return 1
    return 0
}

uart_log_size() {
    stat -c %s "$UART_LOG" 2>/dev/null || echo 0
}

lk_start_uart() {
    rm -f "$UART_LOG"
    : > "$UART_LOG"
    stty -F /dev/ttyS1 921600 raw -echo -iuclc 2>/dev/null || true
    cat /dev/ttyS1 >> "$UART_LOG" 2>/dev/null &
    UART_PID=$!
    usleep 100000 2>/dev/null || sleep 1
}

lk_send_cmd() {
    cmd="$1"
    wait_us="${2:-200000}"
    off="$(uart_log_size)"
    printf '%s\r' "$cmd" > /dev/ttyS1 2>/dev/null || return 1
    if usleep 15000 2>/dev/null; then
        elapsed=15000
        while true; do
            reply="$(tail -c "+$((off + 1))" "$UART_LOG" 2>/dev/null || true)"
            case "$reply" in
                *"]"*) printf '%s' "$reply"; return 0 ;;
            esac
            [ "$elapsed" -ge "$wait_us" ] && break
            usleep 15000 2>/dev/null || break
            elapsed=$((elapsed + 15000))
        done
        printf '%s' "$reply"
    else
        sleep 1
        tail -c "+$((off + 1))" "$UART_LOG" 2>/dev/null || true
    fi
}

lk_sync_prompt() {
    tries=0
    while [ "$tries" -lt 6 ]; do
        out="$(lk_send_cmd "" 250000)"
        case "$out" in
            *"]"*) return 0 ;;
        esac
        tries=$((tries + 1))
    done
    return 1
}

do_hw_revert() {
    rm -f /data/local/tmp/odji/sdr-canvas.bin /data/local/tmp/odji/sdr-canvas.tmp 2>/dev/null || true
    setprop dji.sdrs_agent_service 0 2>/dev/null || true
    # The agent must have let go of Sparrow2 before the reset (was a fixed 400 ms).
    wait_svc_stopped dji_sdrs_agent 400 || true
    pulse_gpio0_reset || true
    # Post-reset settle before the agent restarts: no observable condition
    # (the radio passes through BootROM on its way to stock), kept fixed.
    usleep 300000 2>/dev/null || sleep 1
    setprop dji.sdrs_agent_service 1 2>/dev/null || true
    # Wait up to 14s for stock 2ca3:1020
    if node="$(find_usb_devnode 2ca3 1020 14000)"; then
        log_msg "stock Sparrow2 2ca3:1020 restored at $node"
        return 0
    fi
    log_msg "warning: timed out waiting for stock 2ca3:1020"
    return 1
}

cmd_status() {
    if [ -x "$USB3_CTL" ] && "$USB3_CTL" ping >/dev/null 2>&1; then
        echo "ANALOG_HOOKED"
        return 0
    fi
    if find_usb_devnode 2ca3 1020 0 >/dev/null 2>&1; then
        echo "STOCK_DIGITAL"
        return 0
    fi
    echo "OFFLINE"
    return 1
}

# A Sparrow2 reset while dji_glasses is bound triggers DJI's cp/l1c/dsp
# crash collectors; on 2026-12-13 that ended in a ddr_trace_0 kernel panic.
# Every path that pulses gpio0 or reloads the radio must refuse here.
ui_bound() {
    [ "$(grep -c 0x1c00 /proc/net/unix 2>/dev/null)" != 0 ] && return 0
    case "$(getprop init.svc.dji_glasses 2>/dev/null)" in running|restarting) return 0 ;; esac
    return 1
}

refuse_if_ui_bound() {
    ui_bound || return 1
    log_msg "REFUSED $1: dji_glasses is bound (0x1c00); stop the DJI UI before resetting Sparrow2"
    return 0
}

cmd_revert() {
    if refuse_if_ui_bound revert; then return 3; fi
    acquire_lock || return 1
    log_msg "=== REVERT to stock DJI O4 digital RF ==="
    popup_set "REVERT" "20" "REVERTING TO STOCK DIGITAL RF..." "STOPPING ANALOG RECEIVER"
    rm -f /data/local/tmp/odji/sdr-canvas.bin /data/local/tmp/odji/sdr-canvas.tmp 2>/dev/null || true
    setprop dji.sdrs_agent_service 0 2>/dev/null || true
    wait_svc_stopped dji_sdrs_agent 400 || true

    popup_set "REVERT" "50" "REVERTING TO STOCK DIGITAL RF..." "WIPING VOLATILE RF RAM (HW RESET)"
    pulse_gpio0_reset || true
    # Post-reset settle (no observable condition), as in do_hw_revert.
    usleep 300000 2>/dev/null || sleep 1

    popup_set "REVERT" "75" "REVERTING TO STOCK DIGITAL RF..." "RESTARTING STOCK DJI O4 DIGITAL LINK"
    setprop dji.sdrs_agent_service 1 2>/dev/null || true

    if node="$(find_usb_devnode 2ca3 1020 14000)"; then
        log_msg "revert OK: stock 2ca3:1020 at $node"
        popup_set "DONE" "100" "STOCK DIGITAL RF RESTORED" "VOLATILE ANALOG IMAGE CLEARED"
        popup_dwell 1500
        popup_clear
        return 0
    fi

    log_msg "revert warning: 2ca3:1020 not seen within 14s"
    popup_set "ERROR" "0" "REVERT TIMEOUT" "REBOOT GOGGLES FOR STOCK DIGITAL RF"
    popup_dwell 2000
    popup_clear
    return 1
}

fail_and_revert() {
    reason="$1"
    RF_SETUP_DIRTY=0
    log_msg "SETUP ERROR: $reason -> auto-reverting to stock"
    stop_uart_reader
    popup_set "ERROR" "0" "ANALOG RF SETUP FAILED" "AUTO-REVERTING TO STOCK DIGITAL RF..."
    do_hw_revert || true
    popup_dwell 2000
    popup_clear
    return 1
}

cmd_setup() {
    force_reset="${1:-0}"
    acquire_lock || return 1
    log_msg "=== SETUP volatile Analog RF image ==="

    # Fast path: hook already active in Sparrow2 RAM (unless force_reset requested).
    # Only a radio this script hooked can answer, so only that one is asked.
    if [ "$force_reset" != "1" ] && [ "$(hook_mark_state)" = match ] &&
       [ -x "$USB3_CTL" ] && "$USB3_CTL" ping >/dev/null 2>&1; then
        log_msg "Sparrow2 analog RX hook already active"
        popup_set "DONE" "100" "ANALOG SOURCE READY" "VOLATILE RF IMAGE ALREADY ACTIVE"
        popup_dwell 700
        popup_clear
        return 0
    fi
    if refuse_if_ui_bound setup; then return 3; fi

    # Detect target goggles hardware profile & abort BEFORE touching RF if firmware is unsupported
    prod="$(getprop ro.product.device 2>/dev/null || true)"
    fw_raw="$(getprop dji.prop.external_version 2>/dev/null; echo " "; getprop ro.dji.version 2>/dev/null; echo " "; getprop ro.build.display.id 2>/dev/null; echo " "; head -n 1 /etc/dji_version 2>/dev/null || true)"
    fw_ver="$(printf '%s\n' "$fw_raw" | grep -oE '[0-9]{2}\.[0-9]{2}\.[0-9]{2}\.?[0-9]{2}' | head -n 1 | sed -E 's/^([0-9]{2}\.[0-9]{2}\.[0-9]{2})\.([0-9]{2})$/\1\2/' || true)"
    FW_BASE="/vendor/modem_firmware/sparrow2"
    FW_SUB="$FW_BASE"
    case "$prod" in
        e3t_zv902)
            HOOK_BIN="$VENDOR_ODJI/s2_ap_hook_g3.bin"
            [ -f "$HOOK_BIN" ] || HOOK_BIN="$ODJI_DIR/s2_ap_hook_g3.bin"
            [ -f "$HOOK_BIN" ] || HOOK_BIN="/data/local/tmp/s2_ap_hook.bin"
            OMC_CHECK_ADDR="0x894"
            OMC_SLOT="0x898"
            EXPECTED_OMC="0000a625"
            L1C_CHECK_ADDR="0x71047084"
            PROFILE_NAME="Goggles 3"
            ;;
        e3t_zv300)
            # A version that cannot be read is not a verified one (audit S10): the
            # compiled loader refuses it too, and its failure must not open the shell path.
            if [ "$fw_ver" != "01.00.0900" ] && [ "${ALLOW_UNVERIFIED_FW:-0}" != "1" ]; then
                log_msg "ABORT: unsupported N3 firmware '${fw_ver:-unknown}' (verified: 01.00.0900); refusing to touch Sparrow2 RF"
                popup_set "ERROR" "0" "UNSUPPORTED FIRMWARE (${fw_ver:-UNKNOWN})" "VERIFIED: N3 01.00.0900 ONLY"
                popup_dwell 2000
                popup_clear
                return 1
            fi
            # Always stage from za530_lite (O4 Air Unit Lite) on N3 01.00.0900 so Analog works
            # regardless of which aircraft (za530_pro, wa520, wa530, etc.) is currently linked at root!
            if [ -f "$FW_BASE/za530_lite/ap.img" ] && [ -f "$FW_BASE/za530_lite/l1c.img" ]; then
                FW_SUB="$FW_BASE/za530_lite"
            fi
            HOOK_BIN="$ANALOG_HOME/s2_ap_hook.bin"
            [ -f "$HOOK_BIN" ] || HOOK_BIN="$VENDOR_ODJI/s2_ap_hook.bin"
            [ -f "$HOOK_BIN" ] || HOOK_BIN="$ODJI_DIR/s2_ap_hook.bin"
            [ -f "$HOOK_BIN" ] || HOOK_BIN="/data/local/tmp/s2_ap_hook.bin"
            OMC_CHECK_ADDR="0x88c"
            OMC_SLOT="0x890"
            EXPECTED_OMC="00028781"
            L1C_CHECK_ADDR="0x71047e3c"
            PROFILE_NAME="Goggles N3"
            ;;
        *)
            log_msg "ABORT: unsupported device '$prod' before touching Sparrow2 RF"
            return 1
            ;;
    esac

    if [ ! -x "$DIE_PROBE" ]; then
        fail_and_revert "missing $DIE_PROBE"
        return 1
    fi
    if [ ! -f "$HOOK_BIN" ]; then
        fail_and_revert "missing $HOOK_BIN"
        return 1
    fi

    hook_sz="$(stat -c %s "$HOOK_BIN" 2>/dev/null || echo 0)"
    if [ "$hook_sz" -lt 256 ] || [ "$hook_sz" -gt 24576 ]; then
        fail_and_revert "invalid hook size: $hook_sz"
        return 1
    fi
    copy_sz=$(( (hook_sz + 4095) & ~4095 ))
    copy_hex="$(printf '0x%x' "$copy_sz")"
    log_msg "profile=$PROFILE_NAME ($prod) hook=$HOOK_BIN (${hook_sz}B -> $copy_hex)"

    popup_set "SETUP" "8" "SETTING UP ANALOG RF..." "STOPPING STOCK DIGITAL AGENT (RAM ONLY)"
    RF_SETUP_DIRTY=1
    setprop dji.sdrs_agent_service 0 2>/dev/null || true
    # The agent must have let go of Sparrow2 before the reset (was a fixed 600 ms).
    wait_svc_stopped dji_sdrs_agent 600 || true
    log_msg "dji_sdrs_agent stopped; resetting Sparrow2"

    stage_radio || return 1
    setup_finish && return 0
    [ "$NATIVE_USED" = 0 ] || native_lk_mark_failed
    return 1
}

# Reset Sparrow2 and bring it to LK fastboot. Sets lk_node.
enter_lk() {
    popup_set "SETUP" "16" "SETTING UP ANALOG RF..." "RESETTING SPARROW2 TO BOOTROM"
    pulse_gpio0_reset || { fail_and_revert "gpio0 reset failed"; return 1; }
    br_node="$(find_usb_devnode 2ca3 0040 8000)" || { fail_and_revert "BootROM 2ca3:0040 timeout"; return 1; }
    log_msg "BootROM at $br_node"

    popup_set "SETUP" "24" "SETTING UP ANALOG RF..." "LOADING SPARROW2 LK BOOTLOADER"
    out="$(DIE_PROBE_ALLOW_SEND=1 "$DIE_PROBE" "$br_node" brload /vendor/modem_firmware/sparrow2/bootarea.img 2>&1)"
    case "$out" in
        *"brload OK"*) ;;
        *) fail_and_revert "brload failed: $out"; return 1 ;;
    esac

    lk_node="$(find_usb_devnode 18d1 d00d 8000)" || { fail_and_revert "LK 18d1:d00d timeout"; return 1; }
    log_msg "LK fastboot at $lk_node"
}

# Put the volatile Analog image on the radio and boot it with the compiled
# loader. If it fails, the radio is reset once more (a half-staged LK
# cannot be trusted) and the shell path does the same work in the same start.
# Messages here must not contain the word the PC app takes for a failed start.
NATIVE_USED=0
stage_radio() {
    enter_lk || return 1
    if native_loader_wanted; then
        NATIVE_USED=1
        lk_stage_native && return 0
        NATIVE_USED=0
        native_lk_mark_failed
        if ui_bound; then
            fail_and_revert "dji_glasses came up during setup; no second radio reset"
            return 1
        fi
        log_msg "resetting the radio and using the shell path instead"
        enter_lk || return 1
    fi
    lk_stage_shell
}

# The compiled loader (LK_LOADER, set with CUR_CTX above) replaces ~55 shell round
# trips and saves ~10 s.
#   no_native_loader       create this file to always use the shell path
#   native_loader.failed   boot_id of a failure; shell path until the next reboot
#                          or bundle install
NATIVE_LK_OFF="$ODJI_DIR/no_native_loader"
NATIVE_LK_FAILED="$ODJI_DIR/native_loader.failed"
native_loader_wanted() {
    [ "$prod" = e3t_zv300 ] || return 1
    if [ -e "$NATIVE_LK_OFF" ]; then
        log_msg "native LK loader turned off (no_native_loader); using the shell path"
        return 1
    fi
    if [ -e "$NATIVE_LK_FAILED" ] &&
       [ "$(cat "$NATIVE_LK_FAILED" 2>/dev/null)" = "$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)" ]; then
        log_msg "native LK loader failed earlier since power-on; using the shell path"
        return 1
    fi
    [ -x "$LK_LOADER" ] && return 0
    log_msg "native LK loader missing; using the shell path"
    return 1
}

native_lk_mark_failed() {
    cat /proc/sys/kernel/random/boot_id > "$NATIVE_LK_FAILED" 2>/dev/null
    log_msg "the shell path is used until the next reboot or bundle install"
}

# The loader checks device, firmware, file sizes and hashes before it sends
# anything, and reads back what it wrote before it lets the AP boot.
lk_stage_native() {
    popup_set "SETUP" "40" "SETTING UP ANALOG RF..." "STAGING VOLATILE FIRMWARE (NATIVE)"
    log_msg "staging with $LK_LOADER"
    out="$("$LK_LOADER" --node "$lk_node" --home "$ANALOG_HOME" --fw-base "$FW_BASE" 2>&1)"
    rc=$?
    printf '%s\n' "$out" | while IFS= read -r line; do log_msg "lk_load: $line"; done
    [ "$rc" -ne 0 ] || return 0
    log_msg "native LK loader failed (exit $rc)"
    return 1
}

# The reference LK stage: n3_lk_load.h follows it step by step.
lk_stage_shell() {
    popup_set "SETUP" "32" "SETTING UP ANALOG RF..." "SYNCING SPARROW2 LK CONSOLE"
    lk_start_uart
    lk_sync_prompt || { fail_and_revert "LK UART prompt sync failed"; return 1; }
    log_msg "LK console ready"
    lk_send_cmd "mb 0x6110bcc9 0x57" 200000 >/dev/null

    # Stage all 12 stock images into volatile Sparrow2 RAM (using pinned $FW_SUB on N3)
    log_msg "staging Sparrow2 images from $FW_SUB"
    stage_idx=0
    for spec in \
        "modem-pub_key:$FW_BASE/bootarea.img" \
        "modem-sparrow-scp:$FW_SUB/scp.img" \
        "modem-sparrow-info:/cali/sdr/nvram/share_info.bin" \
        "modem-sparrow-amt:/cali/sdr/nvram/amt.bin" \
        "modem-sparrow-pwr:$FW_SUB/pwr.bin" \
        "modem-sparrow-cpnvram:/cali/sdr/nvram/cp_nvram.bin" \
        "modem-sparrow-rfnvram:/cali/sdr/nvram/rf_nvram.bin" \
        "modem-sparrow-ipc:$FW_SUB/ipc.bin" \
        "modem-sparrow-dsp:$FW_SUB/dsp.img" \
        "modem-sparrow-l1c:$FW_SUB/l1c.img" \
        "modem-sparrow-cp:$FW_SUB/cp.img" \
        "modem-sparrow-ap:$FW_SUB/ap.img"
    do
        stage_idx=$((stage_idx + 1))
        part="${spec%%:*}"
        img="${spec#*:}"
        pct=$((34 + stage_idx * 3))
        popup_set "SETUP" "$pct" "SETTING UP ANALOG RF..." "STAGING VOLATILE FIRMWARE ($stage_idx/12)"
        out="$(DIE_PROBE_ALLOW_SEND=1 "$DIE_PROBE" "$lk_node" fbflash "$part" "$img" 2>&1)"
        case "$out" in
            *OKAY*) ;;
            *) fail_and_revert "fbflash $part failed: $out"; return 1 ;;
        esac
    done
    log_msg "all 12 stock images staged"

    lk_sync_prompt || { fail_and_revert "LK prompt lost after staging"; return 1; }

    popup_set "SETUP" "74" "SETTING UP ANALOG RF..." "VERIFYING & LOADING VOLATILE RX HOOK"
    pre="$(lk_send_cmd "dw $OMC_CHECK_ADDR 8" 250000)"
    if ! printf '%s' "$pre" | grep -qi "$EXPECTED_OMC"; then
        fail_and_revert "OMC slot check failed at $OMC_CHECK_ADDR (expected $EXPECTED_OMC): $pre"
        return 1
    fi

    out="$(DIE_PROBE_ALLOW_SEND=1 "$DIE_PROBE" "$lk_node" fbdownload "$HOOK_BIN" 2>&1)"
    case "$out" in
        *OKAY*) ;;
        *) fail_and_revert "fbdownload hook failed: $out"; return 1 ;;
    esac
    lk_sync_prompt || { fail_and_revert "LK prompt lost after fbdownload"; return 1; }

    lk_send_cmd "mc 0x61128000 0x51000 $copy_hex" 250000 >/dev/null
    lk_send_cmd "mw $OMC_SLOT 0x00051001" 200000 >/dev/null

    # Expand L1C calibrated Band 4 in volatile RAM to 5470.5-5969.5 MHz (RX only)
    popup_set "SETUP" "80" "SETTING UP ANALOG RF..." "EXPANDING 5.8 GHZ ANALOG RX BAND"
    pre_l1c="$(lk_send_cmd "dw $L1C_CHECK_ADDR 4" 350000)"
    if ! printf '%s' "$pre_l1c" | grep -qi "0a8009eb"; then
        lk_sync_prompt >/dev/null 2>&1 || true
        pre_l1c="$(lk_send_cmd "dw $L1C_CHECK_ADDR 4" 350000)"
    fi
    if printf '%s' "$pre_l1c" | grep -qi "0a8009eb"; then
        if [ "$prod" = "e3t_zv902" ]; then
            lk_send_cmd "mw 0x71047078 0x00000000" 60000 >/dev/null
            lk_send_cmd "mw 0x71047084 0x0adf08ec" 60000 >/dev/null
            lk_send_cmd "mw 0x71047088 0x00537924" 60000 >/dev/null
            lk_send_cmd "mw 0x71047090 0x00000000" 60000 >/dev/null
            lk_send_cmd "mw 0x710493f4 0x00000888" 60000 >/dev/null
            lk_send_cmd "mw 0x710493f8 0x000008ec" 60000 >/dev/null
            lk_send_cmd "mw 0x71049408 0x01f40000" 60000 >/dev/null
            lk_send_cmd "mw 0x7104940c 0x02270000" 60000 >/dev/null
            # Lock G3 L1C2 idle scan state permanently in rx_state==2 (100% continuous 5.8 GHz RX,
            # eliminates 320ms/480ms mute window -> enables 50/60 FPS low-latency analog video!)
            pre_l1c2="$(lk_send_cmd "dw 0x7302a860 1" 200000)"
            if printf '%s' "$pre_l1c2" | grep -qi "faf1fbb2"; then
                lk_send_cmd "mw 0x7302a710 0x0a02f04f" 60000 >/dev/null
                lk_send_cmd "mw 0x7302a798 0xf04f1012" 60000 >/dev/null
                lk_send_cmd "mw 0x7302a79c 0x98260a02" 60000 >/dev/null
                lk_send_cmd "mw 0x7302a860 0x0a02f04f" 60000 >/dev/null
                lk_send_cmd "mw 0x7302a890 0xd10fa00e" 60000 >/dev/null
                log_msg "L1C2 continuous 5.8 GHz RX lock applied (rx_state=2 100%)"
            fi
        else
            lk_send_cmd "mw 0x71047e30 0x00000000" 60000 >/dev/null
            lk_send_cmd "mw 0x71047e3c 0x0adf08ec" 60000 >/dev/null
            lk_send_cmd "mw 0x71047e40 0x00537924" 60000 >/dev/null
            lk_send_cmd "mw 0x71047e48 0x00000000" 60000 >/dev/null
            lk_send_cmd "mw 0x7104b054 0x00000888" 60000 >/dev/null
            lk_send_cmd "mw 0x7104b058 0x000008ec" 60000 >/dev/null
            lk_send_cmd "mw 0x7104b064 0x00000064" 60000 >/dev/null
            lk_send_cmd "mw 0x7104b068 0x000001f4" 60000 >/dev/null
            # Lock N3 (01.00.0900) L1C2 idle scan state permanently in rx_state==2 (2-word Mute-Lock:
            # eliminates 320ms/480ms mute windows -> continuous 5.8 GHz RX!)
            # Both words are checked against stock before either is written and read back
            # afterwards (audit P0-12): a half-applied lock (hold set, scan word stock) is the
            # state the slot-hold rules in AR section 20.3 were never measured in.
            pre_l1c2="$(lk_send_cmd "dw 0x73029d94 1" 200000)"
            pre_hold="$(lk_send_cmd "dw 0x73029db0 1" 200000)"
            if printf '%s' "$pre_l1c2" | grep -qi "09122217" && printf '%s' "$pre_hold" | grep -qi "7320d040"; then
                lk_send_cmd "mw 0x73029d94 0x22022217" 60000 >/dev/null
                lk_send_cmd "mw 0x73029db0 0x7320e040" 60000 >/dev/null
                post_l1c2="$(lk_send_cmd "dw 0x73029d94 1" 200000)"
                post_hold="$(lk_send_cmd "dw 0x73029db0 1" 200000)"
                if printf '%s' "$post_l1c2" | grep -qi "22022217" && printf '%s' "$post_hold" | grep -qi "7320e040"; then
                    log_msg "N3 L1C2 2-word Mute-Lock applied and read back (rx_state=2 100%, 0% mute)"
                else
                    # Put both words back to stock rather than leave one of them patched.
                    lk_send_cmd "mw 0x73029db0 0x7320d040" 60000 >/dev/null
                    lk_send_cmd "mw 0x73029d94 0x09122217" 60000 >/dev/null
                    log_msg "WARN: L1C2 Mute-Lock read-back mismatch; both words restored to stock"
                fi
            elif printf '%s' "$pre_l1c2" | grep -qi "22022217" && printf '%s' "$pre_hold" | grep -qi "7320e040"; then
                log_msg "N3 L1C2 2-word Mute-Lock already present"
            else
                log_msg "WARN: L1C2 Mute-Lock words not stock (d94/db0 mismatch); leaving them unpatched"
            fi
            # Install 48B DTCM-gated zero-seize + SHARERAM ring-isolation stub (0x73068000) + DTCM flag (0x2004fff0 = AP 0x7124fff0):
            # Hooks only the final IPC send at 0x73052e1e (bl 0x7305bbf8) inside 0x730528ba.
            # Always forwards every IPC to Eagle DSP (so SFN never skips -> instant retunes with ZERO USB errors).
            # When flag != 0 (active Analog RX) and msg_id == 0xc44b:
            #   1) Zeroes byte [r0+0x17] (Eagle DSP O4 detector RX chains -> 0 seizes, conc%=0%, late=0, 640/640!)
            #   2) Redirects stock RXDFE DMA pointers [r0+0x1c..+0x28] to 0x73200000 (clear of 0x73240000 ring!)
            pre_stub="$(lk_send_cmd "dw 0x73068000 1" 250000)"
            if ! printf '%s' "$pre_stub" | grep -qi "00000000"; then
                pre_stub="$(lk_send_cmd "dw 0x73068000 1" 250000)"
            fi
            pre_seize="$(lk_send_cmd "dw 0x73052e1c 1" 250000)"
            if ! printf '%s' "$pre_seize" | grep -qi "f0084620"; then
                pre_seize="$(lk_send_cmd "dw 0x73052e1c 1" 250000)"
            fi
            if printf '%s' "$pre_stub" | grep -qi "00000000" && printf '%s' "$pre_seize" | grep -qi "f0084620"; then
                lk_send_cmd "mw 0x7124fff0 0x00000000" 60000 >/dev/null
                lk_send_cmd "mw 0x73068000 0xc024f8df" 60000 >/dev/null
                lk_send_cmd "mw 0x73068004 0x1000f8dc" 60000 >/dev/null
                lk_send_cmd "mw 0x73068008 0x8982b159" 60000 >/dev/null
                lk_send_cmd "mw 0x7306800c 0x434bf24c" 60000 >/dev/null
                lk_send_cmd "mw 0x73068010 0xd106429a" 60000 >/dev/null
                lk_send_cmd "mw 0x73068014 0x75c22200" 60000 >/dev/null
                lk_send_cmd "mw 0x73068018 0x61c24a04" 60000 >/dev/null
                lk_send_cmd "mw 0x7306801c 0x62426202" 60000 >/dev/null
                lk_send_cmd "mw 0x73068020 0xf7f36282" 60000 >/dev/null
                lk_send_cmd "mw 0x73068024 0xbf00bde9" 60000 >/dev/null
                lk_send_cmd "mw 0x73068028 0x2004fff0" 60000 >/dev/null
                lk_send_cmd "mw 0x7306802c 0x73200000" 60000 >/dev/null
                lk_send_cmd "mw 0x73052e1c 0xf0154620" 60000 >/dev/null
                lk_send_cmd "mw 0x73052e20 0xb015f8ef" 60000 >/dev/null
                log_msg "N3 L1C2 zero-seize + ring-isolation stub applied (0x73052e1e->0x73068000, flag 0x7124fff0)"
            fi
            # Install 60B 4R 5.8 GHz wakeup stub (0x73068040..0x7306807b) + L1C2 trampoline (0x7305b41e->0x73068041):
            # wakes all 4 RX chains (RXDFE0-3 + RFIC CH0 & CH1) on 5.8 GHz only while the AP hook's request word
            # 0x7124fff4 (L1C DTCM 0x2004fff4, set by CMD_TUNE_5G for QUAD at 10 MHz) is not 0. With it at 0 L1C stays
            # stock 2R, so its RXDFE buffers stay below the capture rings. Same words as LK_QUAD_BODY in n3_lk_load.h.
            # Opt-out: /data/local/tmp/odji/no_quad4r.
            if [ ! -f /data/local/tmp/odji/no_quad4r ]; then
                pre_qstub="$(lk_send_cmd "dw 0x73068040 1" 250000)"
                if ! printf '%s' "$pre_qstub" | grep -qi "00000000"; then
                    pre_qstub="$(lk_send_cmd "dw 0x73068040 1" 250000)"
                fi
                # the three words past the old 48 B stub must be free as well
                pre_qtail=1
                for qa in 0x73068070 0x73068074 0x73068078; do
                    if ! lk_send_cmd "dw $qa 1" 250000 | grep -qi "00000000"; then
                        lk_send_cmd "dw $qa 1" 250000 | grep -qi "00000000" || pre_qtail=0
                    fi
                done
                pre_qtramp="$(lk_send_cmd "dw 0x7305b41c 1" 250000)"
                if ! printf '%s' "$pre_qtramp" | grep -qi "f2464760"; then
                    pre_qtramp="$(lk_send_cmd "dw 0x7305b41c 1" 250000)"
                fi
                if printf '%s' "$pre_qstub" | grep -qi "00000000" && [ "$pre_qtail" = 1 ] && \
                   printf '%s' "$pre_qtramp" | grep -qi "f2464760"; then
                    # request off before the stub can run: L1C stays 2R until the AP hook asks for 4R
                    lk_send_cmd "mw 0x7124fff4 0x00000000" 60000 >/dev/null
                    if lk_send_cmd "dw 0x7124fff4 1" 250000 | grep -qi "00000000"; then
                        lk_send_cmd "mw 0x73068040 0xd1132b02" 60000 >/dev/null
                        lk_send_cmd "mw 0x73068044 0x6f00f5b2" 60000 >/dev/null
                        lk_send_cmd "mw 0x73068048 0xb430d310" 60000 >/dev/null
                        lk_send_cmd "mw 0x7306804c 0x68244c0a" 60000 >/dev/null
                        lk_send_cmd "mw 0x73068050 0x9c02b15c" 60000 >/dev/null
                        lk_send_cmd "mw 0x73068054 0xf8042004" 60000 >/dev/null
                        lk_send_cmd "mw 0x73068058 0x25000c02" 60000 >/dev/null
                        lk_send_cmd "mw 0x7306805c 0x25017025" 60000 >/dev/null
                        lk_send_cmd "mw 0x73068060 0x25027065" 60000 >/dev/null
                        lk_send_cmd "mw 0x73068064 0x250370a5" 60000 >/dev/null
                        lk_send_cmd "mw 0x73068068 0xbc3070e5" 60000 >/dev/null
                        lk_send_cmd "mw 0x7306806c 0x4cfdf246" 60000 >/dev/null
                        lk_send_cmd "mw 0x73068070 0x0c02f2c0" 60000 >/dev/null
                        lk_send_cmd "mw 0x73068074 0xbf004760" 60000 >/dev/null
                        lk_send_cmd "mw 0x73068078 0x2004fff4" 60000 >/dev/null
                        lk_send_cmd "mw 0x7305b41c 0xf2484760" 60000 >/dev/null
                        lk_send_cmd "mw 0x7305b420 0xf2c70c41" 60000 >/dev/null
                        lk_send_cmd "mw 0x7305b424 0x47603c06" 60000 >/dev/null
                        log_msg "N3 L1C2 4R 5.8 GHz wakeup stub applied (0x7305b41e->0x73068040, gated by 0x7124fff4)"
                    else
                        log_msg "WARN: 4R request word 0x7124fff4 did not clear; 4R wakeup stub not applied"
                    fi
                else
                    log_msg "WARN: 4R wakeup stub not applied (0x73068040..0x7306807b or 0x7305b41c not stock)"
                fi
            fi
            # Optional verified N3 l1c_bllk 6 ms seize-gate patch (generated by n3_lk_probe.py)
            if [ -f "$ANALOG_HOME/n3_seize_patch.conf" ]; then
                SEIZE_ADDR=""; SEIZE_ORIG=""; SEIZE_PATCH=""
                load_hex_conf "$ANALOG_HOME/n3_seize_patch.conf"
                if [ -n "$SEIZE_ADDR" ] && [ -n "$SEIZE_ORIG" ] && [ -n "$SEIZE_PATCH" ]; then
                    pre_sz="$(lk_send_cmd "dw $SEIZE_ADDR 1" 150000)"
                    if printf '%s' "$pre_sz" | grep -qi "$SEIZE_ORIG"; then
                        lk_send_cmd "mw $SEIZE_ADDR $SEIZE_PATCH" 60000 >/dev/null
                        log_msg "N3 l1c_bllk 6ms seize-gate patch applied ($SEIZE_ADDR)"
                    fi
                fi
            fi
            # Optional verified N3 624 MHz CP 15.36 MSPS DSP offload hook (generated by n3_lk_probe.py)
            N3_CP_BIN="$ANALOG_HOME/s2_cp_hook_n3.bin"
            if [ -f "$N3_CP_BIN" ] && [ -f "$ANALOG_HOME/n3_cp_offsets.conf" ]; then
                CP_HOOK_LOAD=""
                CP_PATCH_ADDR1=""; CP_ORIG_WORD1=""; CP_PATCH_WORD1=""
                CP_PATCH_ADDR2=""; CP_ORIG_WORD2=""; CP_PATCH_WORD2=""
                load_hex_conf "$ANALOG_HOME/n3_cp_offsets.conf"
                cp_sz="$(stat -c %s "$N3_CP_BIN" 2>/dev/null || echo 0)"
                if [ -n "$CP_HOOK_LOAD" ] && [ -n "$CP_PATCH_ADDR1" ] && [ -n "$CP_ORIG_WORD1" ] && [ -n "$CP_PATCH_WORD1" ] && [ "$cp_sz" -ge 128 ] && [ "$cp_sz" -le 6912 ]; then
                    pre_cp="$(lk_send_cmd "dw $CP_PATCH_ADDR1 8" 300000)"
                    if ! printf '%s' "$pre_cp" | grep -qi "$CP_ORIG_WORD1"; then
                        lk_sync_prompt >/dev/null 2>&1 || true
                        pre_cp="$(lk_send_cmd "dw $CP_PATCH_ADDR1 8" 300000)"
                    fi
                    cp_ok=0
                    if printf '%s' "$pre_cp" | grep -qi "$CP_ORIG_WORD1"; then
                        if [ -z "$CP_PATCH_ADDR2" ] || printf '%s' "$pre_cp" | grep -qi "$CP_ORIG_WORD2"; then
                            cp_ok=1
                        fi
                    fi
                    if [ "$cp_ok" -eq 1 ]; then
                        cp_copy_sz=$(( (cp_sz + 31) & ~31 ))
                        cp_copy_hex="$(printf '0x%x' "$cp_copy_sz")"
                        cp_dl="$(DIE_PROBE_ALLOW_SEND=1 "$DIE_PROBE" "$lk_node" fbdownload "$N3_CP_BIN" 2>&1)"
                        case "$cp_dl" in
                            *OKAY*)
                                lk_sync_prompt >/dev/null 2>&1 || true
                                lk_send_cmd "mc 0x61128000 $CP_HOOK_LOAD $cp_copy_hex" 250000 >/dev/null
                                lk_send_cmd "mw 0x611ff000 0x00000000" 60000 >/dev/null
                                lk_send_cmd "mw 0x611ff050 0x00000000" 60000 >/dev/null
                                lk_send_cmd "mw 0x611ff054 0x00000000" 60000 >/dev/null
                                lk_send_cmd "mw $CP_PATCH_ADDR1 $CP_PATCH_WORD1" 150000 >/dev/null
                                if [ -n "$CP_PATCH_ADDR2" ] && [ -n "$CP_PATCH_WORD2" ]; then
                                    lk_send_cmd "mw $CP_PATCH_ADDR2 $CP_PATCH_WORD2" 150000 >/dev/null
                                fi
                                log_msg "N3 CP 624MHz DSP hook staged ($N3_CP_BIN ${cp_sz}B -> $CP_HOOK_LOAD)"
                                ;;
                            *)
                                log_msg "warning: N3 CP hook fbdownload failed ($cp_dl), using AP fallback"
                                ;;
                        esac
                    else
                        log_msg "warning: N3 CP idle check mismatch at $CP_PATCH_ADDR1, using AP fallback"
                    fi
                fi
            fi
        fi
        log_msg "L1C Band 4 expanded to 5470.5-5969.5 MHz"
    else
        log_msg "warning: L1C check mismatch at $L1C_CHECK_ADDR ($pre_l1c), continuing"
    fi

    # Redirect data-partition tbb entries to stock AP boot path 0x6110bcd4
    popup_set "SETUP" "86" "SETTING UP ANALOG RF..." "BOOTING VOLATILE ANALOG RF IMAGE"
    for addr in 0x6110bcca 0x6110bccb 0x6110bccc 0x6110bccd 0x6110bcce 0x6110bcd0 0x6110bcd1; do
        lk_send_cmd "mb $addr 0x06" 60000 >/dev/null
    done

    DIE_PROBE_ALLOW_SEND=1 "$DIE_PROBE" "$lk_node" fbflash modem-sparrow-dsp "$FW_SUB/dsp.img" >/dev/null 2>&1 || true
    return 0
}

# The AP is booting: wait for it, hand it to the stock agent and check the hook.
setup_finish() {
    # LK hands the port to the booting AP: wait for fastboot 18d1:d00d to drop
    # (was a fixed 2 s). The 2ca3:1020 budget keeps the old 2 s + 20 s total.
    wait_usb_gone 18d1 d00d 2000 || true
    stop_uart_reader

    node="$(find_usb_devnode 2ca3 1020 $((22000 - USB_WAITED_MS)))" || { fail_and_revert "hooked AP 2ca3:1020 timeout"; return 1; }
    hook_mark_set "$node"
    log_msg "hooked AP enumerated 2ca3:1020 at $node"

    popup_set "SETUP" "92" "SETTING UP ANALOG RF..." "STARTING 5.8 GHZ RF FRONT-END"
    setprop dji.sdrs_agent_service 1 2>/dev/null || true
    wait_agent_claimed || true

    popup_set "SETUP" "96" "SETTING UP ANALOG RF..." "VERIFYING ANALOG RX LINK"
    waited=0
    while :; do
        if [ -x "$USB3_CTL" ] && "$USB3_CTL" ping >/dev/null 2>&1; then
            RF_SETUP_DIRTY=0
            log_msg "SETUP OK: Sparrow2 volatile Analog RX online!"
            popup_set "DONE" "100" "ANALOG SOURCE READY" "VOLATILE RAM ONLY - REBOOT RESTORES STOCK"
            popup_dwell 700
            popup_clear
            return 0
        fi
        [ "$waited" -lt 10000 ] || break
        sleep 0.2
        waited=$((waited + 200))
    done

    log_warn "timeout: hooked AP did not answer ping within 10 s"
    fail_and_revert "post-bringup ping failed"
    return 1
}

case "${1:-status}" in
    setup)       cmd_setup 0 ;;
    reset-setup) cmd_setup 1 ;;
    revert)      cmd_revert ;;
    status)      cmd_status ;;
    hook-mark)   hook_mark_state ;;
    *)
        echo "Usage: $0 {setup|reset-setup|revert|status|hook-mark}" >&2
        exit 2
        ;;
esac
