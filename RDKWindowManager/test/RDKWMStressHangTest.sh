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

# Stress test for RDKWindowManager vs. the render thread (WPEFramework freeze / heap corruption).
# Every iteration resolves the EPG instance id through AppManager, then runs a burst of
# REPEAT x 25 JSON-RPC calls over ONE keep-alive curl process, from WORKERS parallel loops.
# The burst hammers the calls that mutate state draw()/update() iterate (z-order, bounds, scale,
# visibility, focus). All changed EPG state is restored at the end.
#
# Usage: RDKWMStressHangTest.sh [iterations]        (default 100)
# Env:   HOST=127.0.0.1  PORT=9998  TIMEOUT=10 (seconds per call, curl -m)
#        WORKERS=6 (parallel loops)  REPEAT=10 (25-call bursts per iteration)
#        FOCUS_TOGGLE=1 (flip focus between EPG and another app; 0 keeps focus on EPG)
#        NO_GDB=1 (skip the automatic gdb backtrace when a hang is detected)
#        VERBOSE=1 (print JSON-RPC error responses)
# Exit:  0 = no hang, 2 = a call timed out (hang reproduced), 3 = WPEFramework restarted (crash)

ITERATIONS="${1:-100}"
HOST="${HOST:-127.0.0.1}"
PORT="${PORT:-9998}"
TIMEOUT="${TIMEOUT:-10}"
WORKERS="${WORKERS:-6}"
REPEAT="${REPEAT:-10}"
FOCUS_TOGGLE="${FOCUS_TOGGLE:-1}"
EPG_APP_ID="com.bskyb.epgui"

URL="http://${HOST}:${PORT}/jsonrpc"
WM="org.rdk.RDKWindowManager.1"
AM="org.rdk.AppManager.1"
STATE_DIR="/tmp/rdkwm_stress.$$"
HANG_FLAG="${STATE_DIR}/hang"

mkdir -p "${STATE_DIR}"

# rpc <worker> <method> [params-json]; sets RESP, RC and logs slow or failed calls.
rpc()
{
    _w="$1"; _m="$2"; _p="$3"
    [ -z "${_p}" ] && _p='{}'
    _t0=$(date +%s)
    RESP=$(curl -s -m "${TIMEOUT}" -d "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"${_m}\",\"params\":${_p}}" "${URL}")
    RC=$?
    _dt=$(( $(date +%s) - _t0 ))
    CALLS=$(( CALLS + 1 ))
    if [ "${RC}" -ne 0 ]; then
        echo "[w${_w}] HANG: ${_m} curl rc=${RC} after ${_dt}s (iteration ${ITER}, call ${CALLS})"
        return 1
    fi
    [ "${_dt}" -ge 2 ] && echo "[w${_w}] SLOW: ${_m} took ${_dt}s (iteration ${ITER})"
    case "${RESP}" in *'"error"'*)
        ERRORS=$(( ERRORS + 1 ))
        [ -n "${VERBOSE}" ] && echo "[w${_w}] rpc error: ${_m} ${RESP}";;
    esac
    return 0
}

# num <key>: first numeric value for "key" in RESP
num() { printf '%s' "${RESP}" | sed -n -E "s/.*\"$1\":(-?[0-9.]+).*/\\1/p"; }

# esc: escape double quotes so a JSON document can be passed as a JSON string parameter
esc() { printf '%s' "$1" | sed 's/"/\\"/g'; }

diagnose()
{
    echo "=============== HANG DIAGNOSTICS ==============="
    PID=$(pidof WPEFramework)
    echo "WPEFramework pid: ${PID}"
    if [ -n "${PID}" ]; then
        echo "threads by wait channel:"
        for t in /proc/"${PID}"/task/*; do cat "${t}/wchan" 2>/dev/null; echo; done | sort | uniq -c | sort -rn | head -n 6
        if [ -z "${NO_GDB}" ] && command -v gdb >/dev/null 2>&1; then
            BT="/tmp/rdkwm_stress_hang_bt.txt"
            echo "capturing all thread backtraces to ${BT} (gdb attach, can take a minute)"
            gdb -q -batch -nx -p "${PID}" -ex 'set pagination off' -ex 'thread apply all bt 30' > "${BT}" 2>&1
        fi
    fi
    # a SIGSEGV/SIGABRT in a hung WPEFramework is reported by the kernel once its crash handler returns
    dmesg 2>/dev/null | grep -E 'sig=(6|11) .*WPEFramework' | tail -n 3
    ls -t /opt/secure/minidumps/WPEFramework_*.dmp 2>/dev/null | head -n 1
    command -v journalctl >/dev/null 2>&1 && journalctl --no-pager -n 3000 2>/dev/null | grep -i -E 'corrupted|malloc\(\)|free\(\)|SIGABRT' | tail -5
    echo "Next: gcore ${PID} (or ssh-gdb the process) before restarting WPEFramework"
    echo "================================================"
}

# cfgesc: escape a string for a double-quoted curl config value
cfgesc() { printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g'; }

# addreq <method> [params-json]: append one request to the curl config in ${BURST}
addreq()
{
    _p="$2"
    [ -z "${_p}" ] && _p='{}'
    [ -n "${BURST_STARTED}" ] && printf 'next\n' >> "${BURST}"
    BURST_STARTED=1
    _body=$(cfgesc "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"$1\",\"params\":${_p}}")
    {
        printf 'url = "%s"\n' "${URL}"
        printf 'data = "%s"\n' "${_body}"
        printf 'max-time = %s\n' "${TIMEOUT}"
        printf 'output = "/dev/null"\n'
    } >> "${BURST}"
}

# Reads the EPG's current state (also used to restore it afterwards).
snapshot()
{
    ITER=0; CALLS=0; ERRORS=0

    # AppManager.getLoadedApps -> EPG instance id (also the window manager client name)
    rpc 0 "${AM}.getLoadedApps" || return 1
    ID=$(printf '%s' "${RESP}" | sed -n "s/.*\"appId\":\"${EPG_APP_ID}\",\"appInstanceId\":\"\([^\"]*\)\".*/\1/p")
    if [ -z "${ID}" ]; then
        echo "${EPG_APP_ID} is not loaded"
        return 1
    fi
    C="{\"client\":\"${ID}\"}"
    CID="{\"clientId\":\"${ID}\"}"

    rpc 0 "${WM}.getFocused" || return 1
    FOCUS=$(printf '%s' "${RESP}" | sed -n 's/.*"result":"\([^"]*\)".*/\1/p')
    rpc 0 "${WM}.getVisibility" "${C}" || return 1
    case "${RESP}" in *'"result":true'*) VIS=true;; *) VIS=false;; esac
    rpc 0 "${WM}.getZOrder" "${CID}" || return 1
    Z=$(num result); Z="${Z:-100}"
    rpc 0 "${WM}.getBounds" "${CID}" || return 1
    BX=$(num x); BY=$(num y); BW=$(num width); BH=$(num height)
    BX="${BX:-0}"; BY="${BY:-0}"; BW="${BW:-1920}"; BH="${BH:-1080}"
    rpc 0 "${WM}.getScale" "${CID}" || return 1
    SX=$(num scaleX); SY=$(num scaleY); SX="${SX:-1}"; SY="${SY:-1}"
    rpc 0 "${WM}.getKeyRepeatsEnabled" || return 1
    case "${RESP}" in *'"result":true'*) KR=true;; *) KR=false;; esac

    # a second client to flip focus to
    OTHER=""
    [ "${FOCUS}" != "${ID}" ] && OTHER="${FOCUS}"
    if [ -z "${OTHER}" ]; then
        rpc 0 "${WM}.getApps" || return 1
        OTHER=$(printf '%s' "${RESP}" | sed 's/.*"result":\[//; s/\].*//' | tr ',' '\n' | tr -d '"' | grep -E '^[0-9a-f]{8}-[0-9a-f]{4}-' | grep -v "${ID}" | head -n 1)
    fi
    [ -z "${OTHER}" ] && OTHER="${ID}"
    return 0
}

# Writes REPEAT copies of a 25-call burst. Mutating calls change values every pass so the
# compositor's list order, geometry and visibility really change under the render thread.
build_burst()
{
    BURST="${STATE_DIR}/burst.cfg"
    printf 'silent\nfail-early\n' > "${BURST}"
    BURST_STARTED=""

    INPUT_CLIENTS=$(esc "{\"clients\":[\"${ID}\"]}")
    INTERCEPT=$(esc "{\"keyCode\":65,\"modifiers\":[\"shift\"],\"client\":\"${ID}\"}")
    LISTENER=$(esc "{\"keys\":[{\"keyCode\":70,\"activate\":true,\"propagate\":false}],\"client\":\"${ID}\"}")

    r=0
    while [ "${r}" -lt "${REPEAT}" ]; do
        za=$(( Z + r % 4 + 1 )); zb=$(( Z - r % 3 - 1 ))
        bw=$(( BW - (r % 3) * 2 - 2 )); bh=$(( BH - (r % 3) * 2 - 2 ))
        if [ $(( r % 2 )) -eq 0 ]; then v1=true; v2=false; sc=0.99; else v1=false; v2=true; sc=0.98; fi
        f1="${ID}"; f2="${ID}"
        [ "${FOCUS_TOGGLE}" = "1" ] && f2="${OTHER}"

        addreq "${WM}.setZOrder" "{\"clientId\":\"${ID}\",\"zOrder\":${za}}"                                   # 1
        addreq "${WM}.setBounds" "{\"clientId\":\"${ID}\",\"x\":${BX},\"y\":${BY},\"width\":${bw},\"height\":${bh}}"  # 2
        addreq "${WM}.setVisible" "{\"client\":\"${ID}\",\"visible\":${v1}}"                                   # 3
        addreq "${WM}.getZOrder" "${CID}"                                                                      # 4
        addreq "${WM}.setScale" "{\"clientId\":\"${ID}\",\"scaleX\":${sc},\"scaleY\":${sc}}"                   # 5
        addreq "${WM}.getBounds" "${CID}"                                                                      # 6
        addreq "${WM}.setFocus" "{\"client\":\"${f1}\"}"                                                       # 7
        addreq "${WM}.getFocused"                                                                              # 8
        addreq "${WM}.setZOrder" "{\"clientId\":\"${ID}\",\"zOrder\":${zb}}"                                   # 9
        addreq "${WM}.getVisibility" "${C}"                                                                    # 10
        addreq "${WM}.setVisible" "{\"client\":\"${ID}\",\"visible\":${v2}}"                                   # 11
        addreq "${WM}.setBounds" "{\"clientId\":\"${ID}\",\"x\":${BX},\"y\":${BY},\"width\":${BW},\"height\":${BH}}"  # 12
        addreq "${WM}.getScale" "${CID}"                                                                       # 13
        addreq "${WM}.setFocus" "{\"client\":\"${f2}\"}"                                                       # 14
        addreq "${WM}.getApps"                                                                                 # 15
        addreq "${WM}.setZOrder" "{\"clientId\":\"${ID}\",\"zOrder\":${Z}}"                                    # 16
        addreq "${WM}.enableKeyRepeats" "{\"enable\":${KR}}"                                                   # 17
        addreq "${WM}.enableInputEvents" "{\"clients\":\"${INPUT_CLIENTS}\",\"enable\":true}"                  # 18
        addreq "${WM}.getLastKeyInfo"                                                                          # 19
        addreq "${WM}.addKeyIntercept" "{\"intercept\":\"${INTERCEPT}\"}"                                      # 20
        addreq "${WM}.removeKeyIntercept" "{\"clientId\":\"${ID}\",\"keyCode\":65,\"modifiers\":\"[\\\"shift\\\"]\"}"  # 21
        addreq "${WM}.addKeyListener" "{\"keyListeners\":\"${LISTENER}\"}"                                     # 22
        addreq "${WM}.removeKeyListener" "{\"keyListeners\":\"${LISTENER}\"}"                                  # 23
        addreq "${WM}.setScale" "{\"clientId\":\"${ID}\",\"scaleX\":${SX},\"scaleY\":${SY}}"                   # 24
        addreq "${WM}.getApps"                                                                                 # 25
        r=$(( r + 1 ))
    done
}

restore()
{
    echo "restoring EPG state (zOrder=${Z} bounds=${BW}x${BH} scale=${SX} visible=${VIS} focus=${FOCUS})"
    rpc 0 "${WM}.setZOrder" "{\"clientId\":\"${ID}\",\"zOrder\":${Z}}"
    rpc 0 "${WM}.setBounds" "{\"clientId\":\"${ID}\",\"x\":${BX},\"y\":${BY},\"width\":${BW},\"height\":${BH}}"
    rpc 0 "${WM}.setScale" "{\"clientId\":\"${ID}\",\"scaleX\":${SX},\"scaleY\":${SY}}"
    rpc 0 "${WM}.setVisible" "{\"client\":\"${ID}\",\"visible\":${VIS}}"
    rpc 0 "${WM}.enableKeyRepeats" "{\"enable\":${KR}}"
    [ -n "${FOCUS}" ] && rpc 0 "${WM}.setFocus" "{\"client\":\"${FOCUS}\"}"
}

worker()
{
    w="$1"
    CALLS=0; ERRORS=0; ITER=0
    while [ "${ITER}" -lt "${ITERATIONS}" ]; do
        [ -f "${HANG_FLAG}" ] && break
        ITER=$(( ITER + 1 ))

        rpc "${w}" "${AM}.getLoadedApps" || { echo "${w}" > "${HANG_FLAG}"; break; }

        curl -K "${BURST}"
        rc=$?
        CALLS=$(( CALLS + 25 * REPEAT ))
        if [ "${rc}" -ne 0 ]; then
            if [ "${rc}" -eq 28 ]; then
                echo "[w${w}] HANG: a burst call timed out after ${TIMEOUT}s (iteration ${ITER})"
            else
                echo "[w${w}] BURST FAILED: curl rc=${rc} (iteration ${ITER}); connection lost or process died"
            fi
            echo "${w}" > "${HANG_FLAG}"
            break
        fi
        [ $(( ITER % 10 )) -eq 0 ] && echo "[w${w}] iteration ${ITER}/${ITERATIONS} ok (calls=${CALLS})"
    done
    echo "[w${w}] finished: iterations=${ITER} calls=${CALLS}"
}

PID0=$(pidof WPEFramework)
echo "RDKWindowManager stress: ${ITERATIONS} iterations x $(( 25 * REPEAT )) calls x ${WORKERS} workers, per-call timeout=${TIMEOUT}s, WPEFramework pid=${PID0}"

if ! snapshot; then
    rm -rf "${STATE_DIR}"
    echo "RESULT: could not read the EPG state"
    exit 1
fi
echo "EPG client ${ID}: zOrder=${Z} bounds=${BW}x${BH} scale=${SX} visible=${VIS}; focus=${FOCUS} other=${OTHER}"
build_burst

n=1
while [ "${n}" -le "${WORKERS}" ]; do
    worker "${n}" &
    n=$(( n + 1 ))
done
wait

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

restore
rm -rf "${STATE_DIR}"
echo "RESULT: no hang detected"
exit 0
