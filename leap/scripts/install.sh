#!/bin/sh
# Hardened AutoRoot v3 boot hook for BlackBerry 10 (runs as 'context' via /var/etc/autostart.conf).
# Key stability fixes over stock AutoRoot v3 install.sh:
# - Skips redundant getroot preinstall once sys.data.getroot is installed and mounted.
# - Drops blanket 'chmod -R 777 /var/pps'.
# - Avoids starting Android just to kill it when Android is not yet running.
# - Bounds all wait loops with timeouts and uses PID-checked lock files.
# - Polls for /base/scripts/ota_info_pps.sh instead of a blind 'sleep 10' and always restores
#   start-android-core.sh on exit via trap.
# - Lets SERVICE_final invoke ota_info_pps.sh (btool) natively without calling switchzone
#   (avoiding OS-slot rollback and runaway migration logging), keeping switchzone only as a fallback.

readonly UPD_DIR="/var/android/"
readonly INST_BASE="/var/rootdata/"
readonly ANDROID_PLAYER="sys.android.gYABgKAOw1czN6neiAT72SGO.ns"
readonly SCRIPT_PATH="/apps/${ANDROID_PLAYER}/native/scripts/"
readonly START_SCRIPT="start-android-core.sh"
readonly BTOOL_PATH="/apps/${ANDROID_PLAYER}/native/system/xbin/btool"
readonly TARGET_LINK="/base/scripts/ota_info_pps.sh"
readonly LOCK_FILE="/tmp/root_update.lock"
readonly LOG_FILE="/tmp/root_update.log"
readonly BTOOL_STARTED="/tmp/btool.started"
readonly BTOOL_DONE="/tmp/btool.done"
readonly RUNLEVEL_FILE="/dev/shmem/runlevel"

INJECTED=0

echo "--- Script started at $(date) ---" > "$LOG_FILE"

log() {
    typeset msg="$(date '+%Y-%m-%d %H:%M:%S') - $1"
    print "$msg"
    print "$msg" >> "$LOG_FILE"
}

run_as() {
    typeset wrapper="$1"
    shift
    log "Executing via $wrapper..."
    $wrapper <<EOF >> "$LOG_FILE" 2>&1
$@
exit
EOF
}

count_android_procs() {
    ls -ld /proc/[0-9]*/as 2>/dev/null | grep -c " android_"
}

restore_start_script() {
    if [ "$INJECTED" -eq 1 ] && [ -f "${INST_BASE}backup/${START_SCRIPT}" ]; then
        log "Restoring original ${START_SCRIPT} in-place..."
        # Use in-place redirection instead of 'cp -f' to preserve the trusted PathTrust inode
        run_as __apps "
            cat \"${INST_BASE}backup/${START_SCRIPT}\" > \"${SCRIPT_PATH}${START_SCRIPT}\"
            chmod 755 \"${SCRIPT_PATH}${START_SCRIPT}\"
        "
        INJECTED=0
    fi
}

cleanup() {
    restore_start_script
    rm -f "$LOCK_FILE"
    log "Script finished. Lock removed."
    echo "--- End of Log ---" >> "$LOG_FILE"
}

manage_android() {
    case "$1" in
    start)
        run_as g_nto "qwaitfor /pps/services/launcher/control 30; print \"msg::start\ndat::${ANDROID_PLAYER},ORIENTATION=0\nid::rootboot\" > /pps/services/launcher/control"
        log "Waiting for Android device nodes..."
        qwaitfor /dev/android/lowmemorykiller 30
        ;;
    stop)
        log "Stopping Android services..."
        run_as __android_root "
            [ -e /dev/android/lowmemorykiller ] && echo shrink:-20 > /dev/android/lowmemorykiller
            sleep 1
            slay -f init 2>/dev/null || true
        "
        run_as __android_system "slay -f shrimp 2>/dev/null || true"
        ;;
    esac
}

wait_android_terminate() {
    typeset max_tries=10
    typeset tries=0
    typeset ttt=$(count_android_procs)

    while [ "$ttt" -gt 0 ] && [ "$tries" -lt "$max_tries" ]; do
        log "Found $ttt active Android processes (try $((tries + 1))/$max_tries). Stopping..."
        manage_android stop
        sleep 2
        ttt=$(count_android_procs)
        tries=$((tries + 1))
    done

    if [ "$ttt" -gt 0 ]; then
        log "WARNING: $ttt Android processes still active after ${max_tries} stop attempts."
        return 1
    fi
    log "All Android processes confirmed stopped."
    return 0
}

wait_android_start_and_link() {
    typeset max_wait=45
    typeset waited=0
    typeset launched=0

    while [ "$waited" -lt "$max_wait" ]; do
        if [ -L "$TARGET_LINK" ]; then
            log "Symlink ${TARGET_LINK} confirmed after ${waited}s."
            # Give start-android-core.sh time to finish before we overwrite it in-place
            sleep 3
            return 0
        fi
        if [ "$launched" -eq 0 ] || [ $((waited % 15)) -eq 0 ]; then
            if [ "$(count_android_procs)" -eq 0 ]; then
                log "Starting Android player (elapsed ${waited}s)..."
                manage_android start
                launched=1
            fi
        fi
        if [ -L "$TARGET_LINK" ]; then
            log "Symlink ${TARGET_LINK} confirmed after ${waited}s."
            sleep 3
            return 0
        fi
        sleep 1
        waited=$((waited + 1))
    done

    log "ERROR: Timed out after ${max_wait}s waiting for ${TARGET_LINK}."
    return 1
}

stage_next_boot_getroot() {
    typeset getroot_dir="${UPD_DIR}getroot"
    typeset next_job="getroot.$(date -t 2>/dev/null || date +%s)"
    log "Staging next-boot getroot (${getroot_dir} -> ${next_job})..."
    run_as __upd "
        if [ ! -f \"${getroot_dir}/META-INF/MANIFEST.MF\" ] && [ -f \"${INST_BASE}getroot.bar\" ]; then
            mkdir -p \"${getroot_dir}\"
            unzip -q -o -d \"${getroot_dir}\" \"${INST_BASE}getroot.bar\"
        fi
    "
    __pps <<EOF >> "$LOG_FILE" 2>&1
        for p_path in /var/pps/system@*/installer@*/upd@*/current@*; do
            if [ -d "\$p_path" ]; then
                for oldf in "\$p_path"/getroot.*@88.88.777; do
                    [ -f "\$oldf" ] || continue
                    base="\${oldf##*/}"
                    name="\${base%%@*}"
                    [ -e "/pps/system/installer/upd/current/\${name}" ] || rm -f "\$oldf"
                done
                print -r "@${next_job}
action::install_apk
package_location::${getroot_dir}
extras::source::apk
" > "\$p_path/${next_job}@88.88.777"
                echo "Staged ${next_job} in: \$p_path"
            fi
        done
        exit 0
EOF
}

# --- Lock handling (with stale PID check) ---
if [ -f "$LOCK_FILE" ]; then
    old_pid=$(cat "$LOCK_FILE" 2>/dev/null)
    if [ -n "$old_pid" ] && kill -0 "$old_pid" 2>/dev/null; then
        log "CRITICAL: Active lock held by PID $old_pid. Aborting."
        exit 1
    fi
    log "Removing stale lock file (PID ${old_pid:-none})."
    rm -f "$LOCK_FILE"
fi
print "$$" > "$LOCK_FILE"
trap cleanup EXIT

# --- Step 1: Immediately re-stage next-boot getroot (fixed dir = 0 disk growth) ---
# Runlevel 0 sud_start deletes /var/android/getroot after mounting sys.data.getroot.
# Re-staging immediately here (and re-verifying in btool after runlevel 'final') ensures
# an interrupted boot cannot permanently drop AutoRoot.
if [ -x "/base/bin/__upd" ] && [ -x "/base/bin/__pps" ]; then
    stage_next_boot_getroot
else
    log "WARNING: __upd/__pps missing (sys.data.getroot not mounted at Runlevel 0)."
fi

# --- Step 2: Ensure clean backup of original start-android-core.sh ---
if [ ! -f "${INST_BASE}backup/${START_SCRIPT}" ]; then
    log "Creating backup of ${START_SCRIPT}..."
    mkdir -p "${INST_BASE}backup"
    run_as __apps "
        if [ ! -f \"${INST_BASE}backup/${START_SCRIPT}\" ]; then
            if grep -q 'ota_info_pps.sh' \"${SCRIPT_PATH}${START_SCRIPT}\" 2>/dev/null; then
                echo 'WARNING: start-android-core.sh already injected; skipping backup overwrite.'
            else
                cp \"${SCRIPT_PATH}${START_SCRIPT}\" \"${INST_BASE}backup/${START_SCRIPT}\"
                chmod 644 \"${INST_BASE}backup/${START_SCRIPT}\"
                echo 'Backup created successfully.'
            fi
        fi
    "
fi

# --- Step 3: Create /base/scripts/ota_info_pps.sh symlink via start-android-core.sh ---
if [ -L "$TARGET_LINK" ]; then
    log "${TARGET_LINK} symlink already present; skipping Android injection."
else
    # Only stop Android if it is already running (avoid starting it just to kill it)
    if [ "$(count_android_procs)" -gt 0 ]; then
        wait_android_terminate
    fi

    log "Phase: Injecting symlink hook into ${START_SCRIPT}"
    INJECTED=1
    run_as __apps "
        chmod 755 \"${SCRIPT_PATH}${START_SCRIPT}\"
        print \"#!/bin/sh\nln -sPf ${BTOOL_PATH} ${TARGET_LINK}\n\" > \"${SCRIPT_PATH}${START_SCRIPT}\"
        cat \"${INST_BASE}backup/${START_SCRIPT}\" >> \"${SCRIPT_PATH}${START_SCRIPT}\"
        chmod 755 \"${SCRIPT_PATH}${START_SCRIPT}\"
    "

    wait_android_start_and_link
    restore_start_script
fi

# --- Step 4: Let SERVICE_final trigger btool natively; fall back to switchzone only if needed ---
if [ -f "$BTOOL_DONE" ] || [ -f "$BTOOL_STARTED" ]; then
    log "btool already triggered; no switchzone needed."
    exit 0
fi

log "Waiting for native boot hook (SERVICE_final -> ota_info_pps.sh)..."
wait_sec=0
final_seen=0
while [ "$wait_sec" -lt 45 ]; do
    if [ -f "$BTOOL_DONE" ] || [ -f "$BTOOL_STARTED" ]; then
        log "btool triggered natively after ${wait_sec}s; skipping switchzone."
        exit 0
    fi
    rl=$(cat "$RUNLEVEL_FILE" 2>/dev/null)
    if [ "$rl" = "final" ]; then
        final_seen=$((final_seen + 1))
        if [ "$final_seen" -ge 8 ]; then
            log "Runlevel 'final' completed without triggering btool; falling back to switchzone."
            break
        fi
    fi
    sleep 1
    wait_sec=$((wait_sec + 1))
done

if [ ! -f "$BTOOL_DONE" ] && [ ! -f "$BTOOL_STARTED" ]; then
    if [ -L "$TARGET_LINK" ]; then
        log "Fallback Action: Zone switch"
        run_as __upd "print '@sz\naction::switchzone\nsession::0\nzone:json:{\"radio\":\"false\",\"os\":\"true\"}\n' > /pps/system/installer/upd/current/sz"
    else
        log "ERROR: ${TARGET_LINK} missing; cannot trigger btool."
        exit 1
    fi
fi

log "SUCCESS: All operations completed."
