#!/bin/bash
# The plugin in a Solo host (W1AW) against the app's chat stack (app_station,
# K2XYZ), joined by named pipes, with every case both ways. See README.md.
#
#   solo-plugin/interop/bench.sh SOLO_HOST PLUGIN_LIB APP_STATION [WORK_DIR]
#
# SOLO_HOST is solo-host from a Solo build, PLUGIN_LIB the plugin's
# libglissando_protocol, APP_STATION this folder's build. It prints one line
# per case, PASS or FAIL, and leaves the logs in WORK_DIR (default: a new
# temporary folder): solo.log, app.log (what the app's chat window would
# show, and the tempo of every frame) and app.err (the app's own log).
# It takes about 16 minutes: the cases run at the speed of the air.
set -u
abs() { (cd "$(dirname "$1")" && echo "$(pwd)/$(basename "$1")"); }
[ $# -ge 3 ] || { echo "usage: $0 SOLO_HOST PLUGIN_LIB APP_STATION [WORK_DIR]" >&2; exit 2; }
HOST=$(abs "$1"); LIB=$(abs "$2"); APP=$(abs "$3"); W=${4:-$(mktemp -d)}
for f in "$HOST" "$LIB" "$APP"; do [ -f "$f" ] || { echo "not found: $f" >&2; exit 2; }; done
mkdir -p "$W/plugins/glissando"; cd "$W" || exit 1
cp "$LIB" plugins/glissando/
rm -f s2a a2s ctl solo.log app.log app.err app.db solo-heard.jsonl; mkfifo s2a a2s ctl
API=http://127.0.0.1:18620/api/v1
"$HOST" --config "$W/solo.json" --mycall W1AW --grid FN31 --no-rig --no-auth --plugin-dir "$W/plugins" \
    --plugins glissando --listen 127.0.0.1 --command-port 18600 --kiss-port 18610 --http-port 18620 \
    --audio-io pipe:a2s,s2a --log-level DEBUG > solo.log 2>&1 & SOLO=$!
( exec tail -f /dev/null > ctl ) & HOLD=$!
"$APP" --call K2XYZ --grid FN20 --rx s2a --tx a2s --db "$W/app.db" < ctl > app.log 2> app.err & APPS=$!
trap 'kill $APPS $SOLO $HOLD 2>/dev/null; wait 2>/dev/null' EXIT
echo "work dir: $W"

app() { echo "$*" > ctl; }
get() { curl -s "$API/$1"; }
post() { curl -s -XPOST "$API/$1" -d "$2"; }
T0=$SECONDS
# wait_for SECONDS DESCRIPTION COMMAND...: PASS when COMMAND succeeds in time.
wait_for() {
    local limit=$1 what=$2; shift 2
    local start=$SECONDS
    while (( SECONDS - start < limit )); do
        if "$@" >/dev/null 2>&1; then printf 'PASS  %-58s %4d s\n' "$what" $((SECONDS - start)); return 0; fi
        sleep 2
    done
    printf 'FAIL  %-58s (gave up after %d s)\n' "$what" "$limit"; return 1
}
in_app() { grep -q -E "$1" app.log; }
count_app() { grep -c -E "$1" app.log; }
# Solo hands each heard broadcast out once, so every answer is kept.
heard_by_solo() { get broadcast/heard | python3 -c "import sys,json; [print(json.dumps(b)) for b in json.load(sys.stdin)['bursts']]" >> solo-heard.jsonl; grep -q -E "$1" solo-heard.jsonl; }
solo_rx() { get session/rx | python3 -c "import sys,json,base64; print(base64.b64decode(json.load(sys.stdin).get('base64','')).decode(errors='replace'))" | grep -q -E "$1"; }
ping_is() { get ping | grep -q -i -E "$1"; }
two_pongs() { [ "$(count_app 'W1AW >> K2XYZ : PONG')" -ge 2 ]; }
app_quiet() { local n; n=$(grep -c "PTT on" app.log); [ "$n" -eq "$(grep -c "PTT off" app.log)" ]; }
sleep 3
until grep -q "AUDIO joined" app.log; do sleep 1; done

echo "== Solo only watching Glissando (nothing selected)"
post listen '{"enabled":true}' >/dev/null
app "cq CQ from the app to a watcher"
wait_for 120 "app CQ heard by the watching plugin" heard_by_solo '"K2XYZ".*to a watcher'
wait_for 60 "app quiet" app_quiet
app "ping W1AW"
wait_for 150 "app ping answered by the watching plugin" in_app 'W1AW >> K2XYZ : PONG'
wait_for 60 "app quiet" app_quiet
sleep 5
app "msg W1AW hello solo are you there"
wait_for 240 "app message read by the plugin (it takes the call)" solo_rx 'hello solo are you there'
wait_for 240 "app message acknowledged by the plugin" in_app 'sent from=K2XYZ to=W1AW status=acknowledged'
curl -s -XDELETE "$API/session" >/dev/null
sleep 15

echo "== Glissando selected in Solo"
post protocol '{"protocol":"glissando"}' >/dev/null
post listen '{"enabled":true}' >/dev/null
post cq '{"text":"hello from solo","grid":"FN31"}' >/dev/null
wait_for 150 "plugin CQ heard by the app" in_app 'received from=W1AW to=\(all\).*text="CQ hello from solo"'
sleep 5
app "cq CQ hello from the app"
wait_for 150 "app CQ heard by the plugin" heard_by_solo '"K2XYZ".*hello from the app'
wait_for 60 "app quiet" app_quiet
sleep 5
post ping '{"peer":"K2XYZ"}' >/dev/null
wait_for 150 "plugin ping answered by the app" ping_is 'answered'
sleep 10
app "ping W1AW"
wait_for 150 "app ping answered by the plugin" two_pongs
wait_for 60 "app quiet" app_quiet
sleep 5
post session '{"peer":"K2XYZ"}' >/dev/null
sleep 1
post session/tx '{"text":"good evening from solo\r"}' >/dev/null
wait_for 240 "plugin message read by the app" in_app 'received from=W1AW to=K2XYZ.*text="good evening from solo"'
wait_for 120 "app acknowledgement sent" app_quiet
sleep 20
app "msg W1AW good evening from the app"
wait_for 240 "app message read by the plugin" solo_rx 'good evening from the app'
wait_for 240 "app message acknowledged by the plugin" in_app 'to=W1AW status=acknowledged.*good evening from the app'
curl -s -XDELETE "$API/session" >/dev/null
sleep 15

echo "== Tempo pinned"
post cq '{"text":"at presto","grid":"FN31","mode":"glissando-g4"}' >/dev/null
wait_for 150 "plugin CQ at G4 heard by the app" in_app 'text="CQ at presto"'
sleep 5
app "auto off"; app "gear 3"; app "cq CQ at allegro"
wait_for 150 "app CQ at G3 heard by the plugin" heard_by_solo 'glissando-g3.*at allegro'
wait_for 60 "app quiet" app_quiet
app "gear 5"; app "cq CQ in a duet"
wait_for 150 "app CQ as a G5 duet heard by the plugin" heard_by_solo 'glissando-g5.*in a duet'
wait_for 60 "app quiet" app_quiet
sleep 5

for g in 3 2 1; do
    post cq "{\"text\":\"tempo $g\",\"grid\":\"FN31\",\"mode\":\"glissando-g$g\"}" >/dev/null
    wait_for 400 "plugin CQ at G$g heard by the app" in_app "received from=W1AW to=\(all\).*text=\"CQ tempo $g\""
    sleep 5
    app "gear $g"; app "cq CQ tempo $g"
    wait_for 400 "app CQ at G$g heard by the plugin" heard_by_solo "glissando-g$g.*tempo $g"
    wait_for 120 "app quiet" app_quiet
    sleep 5
done

# One frame lost: a G4 keying is the 0.6 s chord, then a frame every 6.9 s;
# 4 s from 15.4 s on takes the middle of the third frame.
echo "== A broadcast with a frame lost"
app "gear 4"; app "arm tx 15.4 4"
app "cq CQ a longer call to show what a partial copy looks like"
wait_for 180 "plugin shows the app CQ with a gap" heard_by_solo 'K2XYZ.*\.\.\.'
grep -E 'K2XYZ.*\.\.\.' solo-heard.jsonl | python3 -c "import sys,json; [print('      plugin shows:', json.loads(l)['text']) for l in sys.stdin]"
wait_for 60 "app quiet" app_quiet
sleep 5
app "arm rx 15.4 4"
post cq '{"text":"a longer call to show what a partial copy looks like","grid":"FN31","mode":"glissando-g4"}' >/dev/null
wait_for 180 "app shows the plugin CQ with a gap" in_app 'received from=W1AW to=\(all\).*text="CQ .*\.\.\.'
grep -E 'received from=W1AW to=\(all\).*(longer|partial|\.\.\.)' app.log | sed 's/^/      app shows: /'
echo "== Every broadcast the plugin showed:"
python3 -c "import sys,json; [print('      %s %s: %s' % (b['submode'], b['call'], b['text'])) for b in map(json.loads, open('solo-heard.jsonl'))]"
echo "== Done in $((SECONDS - T0)) s; tempos the app sent and heard:"
grep -o -E "(SENT|HEARD) G[0-9]" app.log | sort | uniq -c | sed 's/^/      /'
app "quit"
