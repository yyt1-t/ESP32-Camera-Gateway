#!/data/data/com.termux/files/usr/bin/sh
# 手机网关启停脚本：start / stop / restart / status / log
# 可用环境变量指定设备流：ESP32_URL=http://<IP>/stream CAM_PORT=8080 sh ctl.sh restart
cd "$(dirname "$0")" || exit 1
PID=cam.pid

case "$1" in
  start)
    if [ -f "$PID" ] && kill -0 "$(cat "$PID")" 2>/dev/null; then echo "already running $(cat "$PID")"; exit 0; fi
    termux-wake-lock 2>/dev/null
    nohup python app.py </dev/null >server.log 2>&1 &
    echo $! > "$PID"
    sleep 1
    echo "started $(cat "$PID")"
    ;;
  stop)
    [ -f "$PID" ] && kill "$(cat "$PID")" 2>/dev/null
    rm -f "$PID"
    echo stopped
    ;;
  restart)
    sh "$0" stop
    sleep 0.5
    sh "$0" start
    ;;
  status)
    if [ -f "$PID" ] && kill -0 "$(cat "$PID")" 2>/dev/null; then echo "running $(cat "$PID")"; else echo stopped; fi
    ;;
  log)
    tail -30 server.log
    ;;
  *)
    echo "usage: $0 start|stop|restart|status|log"
    ;;
esac
