#!/usr/bin/env bash
# qa_exchange.sh <minutes> <customers> <closed> <pre> <continuous> <call> [kills...]
set -u; m=$1; n=$2; shift 2; W=$(mktemp -d); B=${BUILD:-build/release}; mkdir $W/seed
python3 - deploy/seed/exchange.toml $W/seed/exchange.toml "$1" "$2" "$3" "$4" <<'PY'
import re, sys
s = open(sys.argv[1]).read()
s = re.sub(r'(name = "(?:main|growth|micro)"\n)', r'\1closed_seconds = %s\npre_open_seconds = %s\ncontinuous_seconds = %s\nclosing_call_seconds = %s\nclosing_cutoff_seconds = 0\n' % tuple(sys.argv[3:7]), s)
open(sys.argv[2], 'w').write(s)
PY
shift 4
if [ -n "${DISK:-}" ]; then
  # d and e on small disks of their own, which are filled for a while each.
  mkdir $W/d $W/e; mount -t tmpfs -o size=400m tmpfs $W/d; mount -t tmpfs -o size=900m tmpfs $W/e
  ( sleep 100; echo "$(date +%T) FULL data" ; dd if=/dev/zero of=$W/d/fill bs=1M 2>/dev/null; sleep 45; df -m $W/d | tail -1; rm $W/d/fill; echo "$(date +%T) ROOM data"
    sleep 90; echo "$(date +%T) FULL engine"; dd if=/dev/zero of=$W/e/fill bs=1M 2>/dev/null; sleep 45; df -m $W/e | tail -1; rm $W/e/fill; echo "$(date +%T) ROOM engine" ) &
fi
N=${DATA:-1}; export DSE_DISCOVERY=127.0.0.1:28931 DSE_DOMAIN_ID=131 HTTP=28946
for i in $(seq 2 $N); do DSE_DISCOVERY=$DSE_DISCOVERY,127.0.0.1:$((28930+i*10)); done
keep() { ( while [ ! -e $W/end ]; do "$2" >>$W/$1.log 2>&1 & p=$!; echo $p >$W/$1.pid; wait $p; echo "ENDED $1 $?" >>$W/ends; case $1 in data*) sleep ${PAUSE:-1};; *) sleep 1;; esac; done ) & }
for i in $(seq 2 $N); do DSE_NODE_NAME=data-$i DSE_DATA_DIR=$W/d$i DSE_SEED_DIR=$W/seed DSE_DISCOVERY_SERVER=127.0.0.1:$((28930+i*10)) DSE_HEALTH_ADDR=127.0.0.1:$((28980+i)) keep data$i $B/data-service/dse-data-service; datas="${datas:-} data$i"; done
DSE_NODE_NAME=data-1 DSE_DATA_DIR=$W/d DSE_SEED_DIR=$W/seed DSE_DISCOVERY_SERVER=127.0.0.1:28931 DSE_HEALTH_ADDR=127.0.0.1:28932 keep data $B/data-service/dse-data-service
engines=engine
if [ "${ENGINES:-1}" = 3 ]; then engines=; i=2; for k in main growth micro; do i=$((i+1)); DSE_NODE_NAME=engine-$k DSE_MARKETS=$k DSE_DATA_DIR=$W/e$k DSE_HEALTH_ADDR=127.0.0.1:2893$i keep engine-$k $B/matching-engine/dse-matching-engine; engines="$engines engine-$k"; done
else DSE_NODE_NAME=engine DSE_DATA_DIR=$W/e DSE_HEALTH_ADDR=127.0.0.1:28933 keep engine $B/matching-engine/dse-matching-engine; fi
G=${GATEWAYS:-1}; names=; ports=
for i in $(seq $G); do
  DSE_NODE_NAME=gateway-$i DSE_SESSION_SECRET=FAKE-session-secret-of-the-qa-run-0123456789 DSE_WS_CONNECTIONS_PER_ADDRESS=1000 DSE_GUESTS_PER_HOUR=100000 DSE_API_REQUESTS_PER_SECOND=100000 DSE_SIM=on DSE_HEALTH_ADDR=127.0.0.1:$((28950+i)) DSE_FIX_ADDR=127.0.0.1:$((28960+i)) DSE_HTTP_ADDR=127.0.0.1:$((28970+i)) keep gateway$i $B/fix-gateway/dse-fix-gateway
  names="$names gateway$i"; ports="$ports $((28970+i))"
done
python3 ${QA:-/tmp/qa}/balance.py $HTTP $ports & BAL=$!
sleep 10
timeout -k 5 $((m*60+900)) ${PY:-python3} ${SCRIPT:-qa_trade.py} $m $n $W "$@"; s=$?
for i in $(seq $G); do echo "METRICS $i $(curl -s 127.0.0.1:$((28950+i))/metrics | grep -E "^(dse_)?(gateway|sim|sessions)" | cut -c1-90 | tr "\n" ";" | cut -c1-1500)"; done; echo "ENDS $(cat $W/ends 2>/dev/null | tr '\n' ' ')"; for x in $names; do echo "-- $x"; grep -v "unknown variable\|cannot listen" $W/$x.log | tail -25 | cut -c1-220; done; for x in data ${datas:-} $engines $names; do echo "-- $x"; grep -E "WARN|ERROR|CRIT|copy|copies|leads" $W/$x.log | grep -v "unknown variable" | cut -c1-260 | sort | uniq -c | sort -rn | head -12; done
cp $W/*.log ${KEEP:-/tmp} 2>/dev/null; touch $W/end; kill $BAL $(cat $W/*.pid); exit $s
