# chaos.sh <build> <seconds> : rounds of trading with everything killed, stopped and emptied at random
set -u; end=$(($(date +%s) + $2)); bad=0; round=0; export BUILD=$1 QA=$PWD/qa SCRIPT=$PWD/qa/qa_trade.py
while [ $(date +%s) -lt $end ]; do
  round=$((round+1)); export GATEWAYS=$((RANDOM%3+1)) DATA=$((RANDOM%3+1)) ENGINES=$((RANDOM%2*2+1)) PAUSE=$((RANDOM%20+1))
  [ $((RANDOM%2)) = 0 ] && export DSE_DDS_SHARED_MEMORY=off || export DSE_DDS_SHARED_MEMORY=on
  kinds=(gateway stop engine data stopdata wipe gateway data engine); [ $DATA = 1 ] || kinds+=(wipedata wipedata data)
  kills=(); for i in $(seq $((RANDOM%12+4))); do kills+=(${kinds[RANDOM%${#kinds[@]}]}); done
  if [ $((RANDOM%2)) = 0 ]; then day="1 1 $(tests/fakes/open-day.sh) 1"; else day="20 20 $((RANDOM%300+120)) 15"; fi
  echo "=== round $round: shm $DSE_DDS_SHARED_MEMORY gateways $GATEWAYS data $DATA engines $ENGINES pause $PAUSE day $day kills ${kills[*]}"
  bash qa/qa_exchange.sh ${MINUTES:-12} $((RANDOM%40+8)) $day "${kills[@]}" >/tmp/round.txt 2>&1; s=$?
  grep -E "KILL|KICK|CUT W|LONG|JUMP|COPY|NEGATIVE|CASH|LEDGER|CUSTOMERS|WAITS|PROBLEMS|!!|ENDS" /tmp/round.txt | cut -c1-900
  if [ $s != 0 ] || ! grep -q "PROBLEMS 0" /tmp/round.txt; then bad=$((bad+1)); echo "ROUND $round WENT WRONG ($s)"; tail -150 /tmp/round.txt | cut -c1-600; fi
done
echo "$round rounds, $bad wrong"; [ $bad = 0 ]
