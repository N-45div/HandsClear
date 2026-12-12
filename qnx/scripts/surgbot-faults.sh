#!/bin/sh
# Target only. Compare all three joints and the grip from first hold to re-arm.
D=/data/surgbot
B=$D/bin
A=$B/arm_test
cd "$D" || exit 1
if [ -e /dev/surgarm ] && ! "$A" sample >/dev/null 2>&1; then
    echo "Requires the simulator. Leaving the running driver alone." >&2
    exit 1
fi

start()
{
    DEVARM_ARGS= ARMCTL_ARGS= "$D/surgbot-start.sh" >/dev/null 2>&1
}

sample()
{
    values=$("$A" sample 2>/dev/null) || return 1
    set -- $values
    [ "$#" = 7 ] || return 1
    mask=$1 ctl=$2 mon=$3 joints="$4 $5 $6" grip=$7
}

# REARM must remain set all the way through recovery, including the first
# sample with a new controller and the return of the safety lease.
observe()
{
    [ $((mask & 8)) = 8 ] || return 1
    if [ -z "$base" ]; then
        base=$joints
        jaw=$grip
        delta=0.000
    fi
    if [ "$joints" != "$base" ]; then
        delta=$(echo "$base $joints" | awk -v peak="$delta" '{
            for (i=1; i<=3; i++) {
                d=$i-$(i+3); if (d<0) d=-d; if (d>peak) peak=d
            }
            printf "%.7f", peak
        }')
        drift=1
    fi
    [ "$jaw" = "$grip" ] || drift=1
}

# A cleared bit alone does not prove that motion resumed.
move()
{
    before=$joints
    "$A" press 2>/dev/null || return 1     # "rearm NUMBER", the number the arm shows now
    sleep 0.3
    sample && [ "$mask" = 0 ] && [ "$joints" != "$before" ] &&
        [ "$ctl" -gt 0 ] && [ "$mon" -gt 0 ]
}

contender()
{
    "$B/armctl" >/dev/null 2>&1
    [ "$?" = 2 ] && sample && [ "$ctl" = "$owner" ] && [ "$mon" = "$watch" ]
}

exercise()
{
    start && sample && [ "$mask" = 8 ] && [ "$ctl" -gt 0 ] && [ "$mon" -gt 0 ] || return 1
    owner=$ctl watch=$mon home=$joints number=$("$A" number)
    # Try the extra controller while held, then again while moving.
    if [ "$1" != second ] && [ "$1" != swap ]; then
        move || return 1
    fi
    want=10
    case "$1" in
        crash)   kill -KILL "$owner" || return 1 ;;
        hang)    kill -STOP "$owner" || return 1 ;;
        dead)    kill -KILL "$watch" || return 1 ;;
        stopped) kill -STOP "$watch" || return 1 ;;
        driver)
            pid=$(slay -p devarm) || :
            [ -n "$pid" ] && kill -KILL "$pid" || return 1
            i=0
            while [ -e /dev/surgarm ]; do
                [ "$i" -lt 100 ] || return 1
                sleep 0.02
                i=$((i + 1))
            done
            nohup "$B/devarm" </dev/null >>log/devarm.log 2>&1 &
            ;;
        stop)    echo stop >/dev/surgarm || return 1; want=9 ;;
        swap)    kill -KILL "$owner" || return 1; want=8 ;;   # held for start already: the holds do not change
        second)  contender || return 1; want=8 ;;
        busy)    "$A" blocked || return 1 ;;
    esac

    i=0
    while [ "$i" -lt 150 ]; do
        i=$((i + 1))
        if sample; then
            if [ $((mask & 8)) = 8 ]; then
                observe || return 1
            elif [ -n "$base" ]; then
                return 1
            fi
            if [ "$mask" = "$want" ]; then
                case "$mask" in
                    10) shown=SAFETY+REARM ;;
                    9)  shown=ESTOP+REARM ;;
                    8)  shown=REARM ;;
                esac
                break
            fi
        fi
        sleep 0.02
    done
    [ "$shown" != "-" ] || return 1
    case "$1" in
        dead)
            # Wait for the orphan to leave before starting another monitor.
            i=0
            while [ "$ctl" != 0 ]; do
                [ "$i" -lt 100 ] || return 1
                sleep 0.02
                sample && observe || return 1
                i=$((i + 1))
            done
            nohup "$B/safetymon" -w 10000 -m 12 -- "$B/armctl" </dev/null >>log/safetymon.log 2>&1 &
            ;;
        stopped) kill -CONT "$watch" || return 1 ;;
        driver)  [ "$base" != "$home" ] || return 1 ;;
        stop)    "$A" resume || return 1 ;;
    esac

    i=0
    stable=0
    while [ "$stable" -lt 8 ]; do
        [ "$i" -lt 300 ] || return 1
        i=$((i + 1))
        sleep 0.03
        sample && observe || return 1
        if [ "$mask" = 8 ] && [ "$ctl" -gt 0 ] && [ "$mon" -gt 0 ]; then
            stable=$((stable + 1))
        else
            stable=0
        fi
    done
    case "$1" in
        crash|hang|dead|driver|swap) [ "$ctl" != "$owner" ] || return 1 ;;
        *) [ "$ctl" = "$owner" ] || return 1 ;;
    esac
    if [ "$1" = dead ]; then [ "$mon" != "$watch" ] || return 1; fi
    back=yes
    # A new controller is a new state of the arm: a start number shown before it is no good now.
    if [ "$1" = swap ]; then
        new=$("$A" number)
        [ -n "$new" ] && [ "$new" != "$number" ] || return 1
    fi
    [ "$drift" = 0 ] && move || return 1
    if [ "$1" = second ]; then
        contender && [ "$mask" = 0 ] || return 1
    fi
    armed=yes
}

row()
{
    shown=- delta=- back=no armed=no base= drift=0
    exercise "$1" || failed=1
    printf '%-24s %-14s %12s %8s %8s\n' "$2" "$shown" "$delta" "$back" "$armed"
}

failed=0
printf '%-24s %-14s %12s %8s %8s\n' "fault" "hold" "max deg" "stack" "re-arm"
row crash   "controller killed"
row hang    "controller hung"
row dead    "monitor killed"
row stopped "monitor stopped"
row driver  "driver killed/restarted"
row stop    "stop written"
row swap    "controller replaced"
row second  "second controller"
row busy    "rearm while held"
start || failed=1
exit "$failed"
