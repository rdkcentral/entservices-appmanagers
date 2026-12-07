#!/bin/sh

###
# If not stated otherwise in this file or this component's LICENSE
# file the following copyright and licenses apply:
#
# Copyright 2026 RDK Management
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
###

# Stress test for LifecycleManager hangs. SpawnApp() holds mAdminLock while a first launch waits for
# the single state-transition worker to reach LOADING; that worker's follow-up notifications need the
# same lock, so a first launch racing other transitions can deadlock both.
#
# Workers (run in parallel):
#   launcher  one per app in LAUNCH_APPS: launchApp -> setTargetAppState burst (alternately overlapping
#             and followed by killApp) -> killApp, repeated ITERATIONS times (first launch every time)
#   flapper   FLAPPERS loops that flip FLAP_APP between PAUSED/ACTIVE/SUSPENDED so the worker queue
#             always has transitions pending
#   prober    every second takes mAdminLock (setTargetAppState on an unknown instance) and calls
#             AppManager.getLoadedApps; a timeout means a hang
#
# Usage: LifecycleStressHangTest.sh [iterations]        (default 100)
# Env:   HOST=127.0.0.1 PORT=9998 TIMEOUT=30 (per call) PROBE_TIMEOUT=10
#        LAUNCH_APPS="Tubi ParamountPlus Sportsnet"  FLAP_APP=Spotify  (must be installed)
#        FLAPPERS=2  BURST=12 (setTargetAppState calls per launch)  FLAP_BURST=30
#        NO_GDB=1 (skip the gdb backtrace on a hang)  VERBOSE=1 (print JSON-RPC errors)
#        SAMPLE_INTERVAL=10 (seconds between [sample] lines with CMA/GPU heap/fd counts; 0 disables)
# Exit:  0 = no hang, 2 = a call timed out (hang reproduced), 3 = WPEFramework restarted (crash)

ITERATIONS="${1:-100}"
HOST="${HOST:-127.0.0.1}"
PORT="${PORT:-9998}"
TIMEOUT="${TIMEOUT:-30}"
PROBE_TIMEOUT="${PROBE_TIMEOUT:-10}"
LAUNCH_APPS="${LAUNCH_APPS:-Tubi ParamountPlus Sportsnet}"
FLAP_APP="${FLAP_APP:-Spotify}"
FLAPPERS="${FLAPPERS:-2}"
BURST="${BURST:-12}"
FLAP_BURST="${FLAP_BURST:-30}"
SAMPLE_INTERVAL="${SAMPLE_INTERVAL:-10}"

URL="http://${HOST}:${PORT}/jsonrpc"
AM="org.rdk.AppManager.1"
ACLM="org.rdk.AppcLifecycleManager.1"
WM="org.rdk.RDKWindowManager.1"
DUMMY_ID="00000000-0000-0000-0000-000000000000"
STATE_DIR="/tmp/lifecycle_stress.$$"
HANG_FLAG="${STATE_DIR}/hang"
DIAG_FLAG="${STATE_DIR}/diag"
DONE_FLAG="${STATE_DIR}/done"

mkdir -p "${STATE_DIR}"
CALL_TIMEOUT="${TIMEOUT}"

# rpc <worker> <method> [params-json]; sets RESP and RC, logs slow or failed calls.
rpc()
{
    _w="$1"; _m="$2"; _p="$3"
    [ -z "${_p}" ] && _p='{}'
    _t0=$(date +%s)
    RESP=$(curl -s -m "${CALL_TIMEOUT}" -d "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"${_m}\",\"params\":${_p}}" "${URL}")
    RC=$?
    _dt=$(( $(date +%s) - _t0 ))
    CALLS=$(( CALLS + 1 ))
    if [ "${RC}" -ne 0 ]; then
        echo "[${_w}] HANG: ${_m} curl rc=${RC} after ${_dt}s (iteration ${ITER})"
        return 1
    fi
    [ "${_dt}" -ge 5 ] && echo "[${_w}] SLOW: ${_m} took ${_dt}s (iteration ${ITER})"
    case "${RESP}" in *'"error"'*)
        ERRORS=$(( ERRORS + 1 ))
        [ -n "${VERBOSE}" ] && echo "[${_w}] rpc error: ${_m} ${RESP}";;
    esac
    return 0
}

cfgesc() { printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g'; }

# id_of <app>: instance id of a loaded app from RESP (AppManager.getLoadedApps response)
id_of() { printf '%s' "${RESP}" | sed -n "s/.*\"appId\":\"$1\",\"appInstanceId\":\"\([^\"]*\)\".*/\1/p"; }

state_for()
{
    case $(( $1 % 6 )) in
        0) echo PAUSED;; 1) echo ACTIVE;; 2) echo SUSPENDED;; 3) echo ACTIVE;; 4) echo PAUSED;; *) echo ACTIVE;;
    esac
}

# mkburst <file> <idA> <idB> <count>: curl config firing setTargetAppState on both ids over one connection
mkburst()
{
    _f="$1"; _a="$2"; _b="$3"; _n="$4"
    printf 'silent\nfail-early\n' > "${_f}"
    _i=0
    while [ "${_i}" -lt "${_n}" ]; do
        _id="${_a}"
        [ $(( _i % 2 )) -eq 1 ] && _id="${_b}"
        [ $(( _i % 7 )) -eq 6 ] && _id="${DUMMY_ID}"
        _body=$(cfgesc "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"${ACLM}.setTargetAppState\",\"params\":{\"appInstanceId\":\"${_id}\",\"targetState\":\"$(state_for "${_i}")\",\"launchIntent\":\"\"}}")
        [ "${_i}" -gt 0 ] && printf 'next\n' >> "${_f}"
        {
            printf 'url = "%s"\n' "${URL}"
            printf 'data = "%s"\n' "${_body}"
            printf 'max-time = %s\n' "${TIMEOUT}"
            printf 'output = "/dev/null"\n'
        } >> "${_f}"
        _i=$(( _i + 1 ))
    done
}

# fail <worker> <rc> <what>: report a failed burst and raise the hang flag
fail()
{
    if [ "$2" -eq 28 ]; then
        echo "[$1] HANG: $3 timed out after ${TIMEOUT}s (iteration ${ITER})"
    else
        echo "[$1] FAILED: $3 curl rc=$2 (iteration ${ITER}); connection lost or process died"
    fi
    echo "$1" > "${HANG_FLAG}"
}

launcher()
{
    w="launcher-$1"; app="$2"
    CALLS=0; ERRORS=0; ITER=0; CALL_TIMEOUT="${TIMEOUT}"
    cfg="${STATE_DIR}/${w}.cfg"
    while [ "${ITER}" -lt "${ITERATIONS}" ]; do
        [ -f "${HANG_FLAG}" ] && break
        ITER=$(( ITER + 1 ))

        rpc "${w}" "${AM}.launchApp" "{\"appId\":\"${app}\"}" || { echo "${w}" > "${HANG_FLAG}"; break; }

        # the instance id exists once the app reaches LOADING
        id=""; tries=0
        while [ -z "${id}" ] && [ "${tries}" -lt 40 ]; do
            rpc "${w}" "${AM}.getLoadedApps" || { echo "${w}" > "${HANG_FLAG}"; break 2; }
            id=$(id_of "${app}")
            tries=$(( tries + 1 ))
        done

        if [ -n "${id}" ]; then
            mkburst "${cfg}" "${id}" "${FLAP_ID}" "${BURST}"
            if [ $(( ITER % 2 )) -eq 0 ]; then
                # state changes in flight while the app is killed
                curl -K "${cfg}" &
                bpid=$!
                rpc "${w}" "${AM}.killApp" "{\"appId\":\"${app}\"}" || { echo "${w}" > "${HANG_FLAG}"; break; }
                wait "${bpid}"; rc=$?
                [ "${rc}" -ne 0 ] && { fail "${w}" "${rc}" "setTargetAppState burst"; break; }
            else
                curl -K "${cfg}"; rc=$?
                [ "${rc}" -ne 0 ] && { fail "${w}" "${rc}" "setTargetAppState burst"; break; }
                rpc "${w}" "${AM}.killApp" "{\"appId\":\"${app}\"}" || { echo "${w}" > "${HANG_FLAG}"; break; }
            fi
        else
            rpc "${w}" "${AM}.killApp" "{\"appId\":\"${app}\"}" || { echo "${w}" > "${HANG_FLAG}"; break; }
        fi
        [ $(( ITER % 10 )) -eq 0 ] && echo "[${w}] iteration ${ITER}/${ITERATIONS} ok (calls=${CALLS})"
    done
    echo "[${w}] finished: iterations=${ITER} calls=${CALLS} rpc-errors=${ERRORS}"
}

flapper()
{
    w="flapper-$1"
    ITER=0
    cfg="${STATE_DIR}/${w}.cfg"
    mkburst "${cfg}" "${FLAP_ID}" "${FLAP_ID}" "${FLAP_BURST}"
    while [ ! -f "${DONE_FLAG}" ] && [ ! -f "${HANG_FLAG}" ]; do
        ITER=$(( ITER + 1 ))
        curl -K "${cfg}"; rc=$?
        [ "${rc}" -ne 0 ] && { fail "${w}" "${rc}" "state flap burst"; break; }
    done
}

# Steady growth of these across launch/kill cycles means a leak; fence errors mean the render thread is stuck in the GPU driver.
sampler()
{
    while [ ! -f "${DONE_FLAG}" ] && [ ! -f "${HANG_FLAG}" ]; do
        gfx=$(awk '/ GFX0$/{print $(NF-2)}' /proc/brcm/core 2>/dev/null)
        main=$(awk '/ MAIN$/{print $(NF-2)}' /proc/brcm/core 2>/dev/null)
        cma=$(awk '/CmaFree/{print $2}' /proc/meminfo)
        spid=$(pidof WPEFramework)
        fds=$(ls /proc/"${spid}"/fd 2>/dev/null | wc -l)
        fence=$(dmesg 2>/dev/null | grep -c 'Not a fence')
        echo "[sample] cmaFreeKB=${cma} GFX0=${gfx} MAIN=${main} wpeFds=${fds} fenceErrors=${fence}"
        sleep "${SAMPLE_INTERVAL}"
    done
}

# Takes mAdminLock via an unknown instance id and asks AppManager for its apps; captures stacks on the first stall.
prober()
{
    w="prober"
    CALLS=0; ERRORS=0; ITER=0; CALL_TIMEOUT="${PROBE_TIMEOUT}"
    while [ ! -f "${DONE_FLAG}" ] && [ ! -f "${HANG_FLAG}" ]; do
        ITER=$(( ITER + 1 ))
        rpc "${w}" "${ACLM}.setTargetAppState" "{\"appInstanceId\":\"${DUMMY_ID}\",\"targetState\":\"ACTIVE\",\"launchIntent\":\"\"}" || { diagnose; echo "${w}" > "${HANG_FLAG}"; break; }
        rpc "${w}" "${AM}.getLoadedApps" || { diagnose; echo "${w}" > "${HANG_FLAG}"; break; }
        sleep 1
    done
}

diagnose()
{
    # one capture per run; the prober calls this while the stall is still in progress
    [ -f "${DIAG_FLAG}" ] && return
    : > "${DIAG_FLAG}"
    echo "=============== HANG DIAGNOSTICS ==============="
    PID=$(pidof WPEFramework)
    echo "WPEFramework pid: ${PID}"
    if [ -n "${PID}" ]; then
        echo "threads by wait channel:"
        for t in /proc/"${PID}"/task/*; do cat "${t}/wchan" 2>/dev/null; echo; done | sort | uniq -c | sort -rn | head -n 6
        if [ -z "${NO_GDB}" ] && command -v gdb >/dev/null 2>&1; then
            BT="/tmp/lifecycle_stress_hang_bt.txt"
            echo "capturing all thread backtraces to ${BT} (gdb attach stops the process, can take a minute)"
            gdb -q -batch -nx -p "${PID}" -ex 'set pagination off' -ex 'thread apply all bt 30' > "${BT}" 2>&1
            echo "threads blocked on a lock or inside AppManager/ASAppManager/XCast/LifecycleManager:"
            awk '/^Thread [0-9]+ /{hdr=$0; shown=0; next} /pthread_mutex_lock|CriticalSection|__lll_lock_wait|recursive_mutex|AppManagerImplementation|ASAppManager|XCast|LifecycleManager|SpawnApp|Communicator|Invoke/ { if (!shown) { print hdr; shown=1 } print "   " $0 }' "${BT}" | cut -c1-170 | head -n 120
        fi
    fi
    dmesg 2>/dev/null | grep -E 'sig=(6|11) .*WPEFramework' | tail -n 3
    ls -t /opt/secure/minidumps/WPEFramework_*.dmp 2>/dev/null | head -n 1
    echo "Next: gcore ${PID} before restarting WPEFramework; stall window is also in /opt/logs/wpeframework.log (look for 'IPC method Invoke failed due to timeout')"
    echo "================================================"
}

cleanup_apps()
{
    CALLS=0; ERRORS=0; ITER=0; CALL_TIMEOUT=10
    for app in ${LAUNCH_APPS} ${FLAP_APP}; do
        case " ${INITIAL_LOADED} " in *" ${app} "*) continue;; esac
        rpc cleanup "${AM}.killApp" "{\"appId\":\"${app}\"}"
    done
    [ -n "${FOCUS0}" ] && rpc cleanup "${WM}.setFocus" "{\"client\":\"${FOCUS0}\"}"
}

PID0=$(pidof WPEFramework)
CALLS=0; ERRORS=0; ITER=0
echo "LifecycleManager stress: ${ITERATIONS} launch/kill cycles each for: ${LAUNCH_APPS}; flap app ${FLAP_APP} x ${FLAPPERS} flappers; WPEFramework pid=${PID0}"

# plugins must be up
for c in org.rdk.AppcLifecycleManager org.rdk.LifecycleManager org.rdk.AppManager; do
    st=$(curl -s -m 6 -d "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"Controller.1.status@${c}\"}" "${URL}" | sed -n 's/.*"state":"\([a-z]*\)".*/\1/p')
    if [ "${st}" != "activated" ]; then
        echo "${c} is not activated (state='${st}')"
        rm -rf "${STATE_DIR}"
        exit 1
    fi
done

rpc setup "${WM}.getFocused" || { rm -rf "${STATE_DIR}"; exit 1; }
FOCUS0=$(printf '%s' "${RESP}" | sed -n 's/.*"result":"\([^"]*\)".*/\1/p')

rpc setup "${AM}.getInstalledApps" || { rm -rf "${STATE_DIR}"; exit 1; }
for app in ${LAUNCH_APPS} ${FLAP_APP}; do
    case "${RESP}" in *"\"appId\":\"${app}\""*) ;; *) echo "${app} is not installed"; rm -rf "${STATE_DIR}"; exit 1;; esac
done

rpc setup "${AM}.getLoadedApps" || { rm -rf "${STATE_DIR}"; exit 1; }
INITIAL_LOADED=$(printf '%s' "${RESP}" | sed 's/},{/}\n{/g' | sed -n 's/.*"appId":"\([^"]*\)".*/\1/p' | tr '\n' ' ')

# the flap app stays loaded for the whole run
FLAP_ID=$(id_of "${FLAP_APP}")
if [ -z "${FLAP_ID}" ]; then
    echo "launching ${FLAP_APP} as the state-flap target"
    rpc setup "${AM}.launchApp" "{\"appId\":\"${FLAP_APP}\"}" || { rm -rf "${STATE_DIR}"; exit 1; }
    tries=0
    while [ -z "${FLAP_ID}" ] && [ "${tries}" -lt 60 ]; do
        sleep 1
        rpc setup "${AM}.getLoadedApps" || { rm -rf "${STATE_DIR}"; exit 1; }
        FLAP_ID=$(id_of "${FLAP_APP}")
        tries=$(( tries + 1 ))
    done
fi
if [ -z "${FLAP_ID}" ]; then
    echo "${FLAP_APP} did not load"
    rm -rf "${STATE_DIR}"
    exit 1
fi
echo "flap target ${FLAP_APP} instance ${FLAP_ID}; initial focus ${FOCUS0}"

prober &
PROBER_PID=$!

SAMPLER_PID=""
if [ "${SAMPLE_INTERVAL}" -gt 0 ]; then
    sampler &
    SAMPLER_PID=$!
fi

n=1
while [ "${n}" -le "${FLAPPERS}" ]; do
    flapper "${n}" &
    FLAP_PIDS="${FLAP_PIDS} $!"
    n=$(( n + 1 ))
done

n=1
LAUNCH_PIDS=""
for app in ${LAUNCH_APPS}; do
    launcher "${n}" "${app}" &
    LAUNCH_PIDS="${LAUNCH_PIDS} $!"
    n=$(( n + 1 ))
done

for p in ${LAUNCH_PIDS}; do wait "${p}"; done
: > "${DONE_FLAG}"
for p in ${FLAP_PIDS} ${PROBER_PID} ${SAMPLER_PID}; do wait "${p}"; done

PID1=$(pidof WPEFramework)
if [ "${PID0}" != "${PID1}" ]; then
    echo "WPEFramework pid changed ${PID0} -> ${PID1}: it crashed and restarted, check /opt/secure/minidumps"
    rm -rf "${STATE_DIR}"
    echo "RESULT: CRASH REPRODUCED"
    exit 3
fi

if [ -f "${HANG_FLAG}" ]; then
    diagnose
    rm -rf "${STATE_DIR}"
    echo "RESULT: HANG REPRODUCED"
    exit 2
fi

cleanup_apps
rm -rf "${STATE_DIR}"
echo "RESULT: no hang detected"
exit 0
