const $ = id => document.getElementById(id);
const img = $('screen'), mask = $('mask'), live = $('live');
let seqPrev = 0, tsPrev = 0, retryTimer = null;

/* 顶栏时钟 + 画面时间戳，每秒刷新一次 */
function tickClock() {
  const d = new Date();
  const p = n => String(n).padStart(2, '0');
  const text = `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`;
  $('clock').textContent = text;
  $('stamp').textContent = text;
}

/* 画面加载成功：隐藏遮罩、点亮 LIVE、记录分辨率 */
function onFrame() {
  mask.classList.add('hide');
  live.classList.remove('off');
  live.querySelector('.tag').textContent = 'LIVE';
  $('sRes').textContent = `${img.naturalWidth}×${img.naturalHeight}`;
}

/* 画面断开：显示遮罩并 1 秒后重连 */
function onFail() {
  mask.classList.remove('hide');
  $('maskText').textContent = '信号中断，正在重连…';
  live.classList.add('off');
  live.querySelector('.tag').textContent = 'OFFLINE';
  clearTimeout(retryTimer);
  retryTimer = setTimeout(connect, 1000);
}

/* 重新挂载 /stream（加时间戳绕过缓存） */
function connect() {
  img.src = '/stream?t=' + Date.now();
  img.onload = onFrame;
  img.onerror = onFail;
}

/* 秒数格式化为 mm:ss */
function fmtSec(sec) {
  const m = Math.floor(sec / 60);
  const s = Math.floor(sec % 60);
  return `${String(m).padStart(2, '0')}:${String(s).padStart(2, '0')}`;
}

/* 更新顶栏状态胶囊：在线 / 节能 / 离线 */
function setTopState(kind, text) {
  const pill = $('topState');
  pill.className = 'state-pill ' + kind;
  $('topStateText').textContent = text;
}

/* 轮询网关 /status，更新侧栏指标、顶栏状态与画面上角标 */
async function pollStatus() {
  try {
    const r = await fetch('/status', { cache: 'no-store' });
    const s = await r.json();
    const now = performance.now();
    if (seqPrev && now > tsPrev && s.seq > seqPrev) {
      const fps = (s.seq - seqPrev) * 1000 / (now - tsPrev);
      $('sFps').textContent = `${fps.toFixed(1)} fps`;
    }
    seqPrev = s.seq; tsPrev = now;

    const eco = s.pwr_state === 'eco';
    const online = !!s.device_online;
    $('sUp').textContent = s.upstream_ok ? '在线' : '离线';
    $('sUp').className = 'pill-mini ' + (s.upstream_ok ? 'ok' : 'bad');
    $('sHbeat').textContent = online ? '正常' : '失联';
    $('sHbeat').className = 'v ' + (online ? 'ok' : 'bad');
    $('sMode').textContent = eco ? '节能低速' : '全速推流';
    $('sMode').className = 'tv ' + (eco ? 'warn' : 'ok');
    $('sTemp').textContent = (typeof s.temp_c === 'number' && s.temp_c > -50) ? `${s.temp_c.toFixed(1)} ℃` : '--';
    $('sSize').textContent = s.frame_bytes ? `${(s.frame_bytes / 1024).toFixed(1)} KB` : '--';
    $('sViews').textContent = `${s.viewers} 路`;
    if (s.esp32_host) $('gwDev').textContent = s.esp32_host;  // 设备地址来自网关实际拉流目标 | esp32_host | → 无需在前端写死 IP

    if (!online || !s.upstream_ok) setTopState('off', '离线');
    else if (eco) setTopState('eco', '节能低速');
    else setTopState('online', '实时监控中');

    const tag = live.querySelector('.tag');
    if (!s.upstream_ok) {
      live.classList.add('off'); tag.textContent = 'NO SIGNAL';
      $('meta').textContent = '无信号';
    } else if (eco) {
      live.classList.remove('off'); tag.textContent = 'ECO';
      $('meta').textContent = `${img.naturalWidth || '--'}×${img.naturalHeight || '--'} · 节能 ${s.target_fps ?? 3} fps`;
    } else {
      live.classList.remove('off'); tag.textContent = 'LIVE';
      $('meta').textContent = `${img.naturalWidth || '--'}×${img.naturalHeight || '--'} · ${$('sFps').textContent.replace(' fps', '')} fps`;
    }
  } catch (e) { /* 网关暂时不可达时保持上一状态 */ }
}

/* 全屏切换：对画面容器进入/退出系统全屏 */
function toggleFullscreen() {
  if (document.fullscreenElement) document.exitFullscreen();
  else $('stage').requestFullscreen().catch(() => {});
}

/* 抓取当前帧存成 JPG 下载 */
function snapshot() {
  if (!img.naturalWidth) return;
  const c = document.createElement('canvas');
  c.width = img.naturalWidth; c.height = img.naturalHeight;
  c.getContext('2d').drawImage(img, 0, 0);
  c.toBlob(b => {
    const a = document.createElement('a');
    a.href = URL.createObjectURL(b);
    const p = n => String(n).padStart(2, '0');
    const d = new Date();
    a.download = `cam-${d.getFullYear()}${p(d.getMonth() + 1)}${p(d.getDate())}-${p(d.getHours())}${p(d.getMinutes())}${p(d.getSeconds())}.jpg`;
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 2000);
  }, 'image/jpeg', 0.92);
}

/* 清屏开关：隐藏/显示画面上的角标、时间戳、分辨率与检测框，状态存 localStorage；只换图标、文字固定“清屏”避免按钮宽度跳动 */
function toggleClean(force) {
  const on = typeof force === 'boolean' ? force : !document.body.classList.contains('clean');
  document.body.classList.toggle('clean', on);
  $('btnClean').classList.toggle('active', on);
  if (on) octx.clearRect(0, 0, overlay.width, overlay.height);
  try { localStorage.setItem('camClean', on ? '1' : '0'); } catch (e) {}
}

$('btnFull').onclick = toggleFullscreen;   // 进入/退出全屏 | 画面容器 | → 无返回
$('btnShot').onclick = snapshot;           // 下载当前帧 JPG | 画面有效时 | → 触发浏览器下载
$('btnClean').onclick = () => toggleClean(); // 切换清屏模式 | 隐藏/显示叠加信息 | → 状态写入 localStorage
$('btnReload').onclick = () => { clearTimeout(retryTimer); connect(); }; // 手动重连流 | 重置定时器 | → 重新请求 /stream

/* 设备日志弹窗：通过网关代理走 WiFi 拉取 ESP32 /logs，弹窗开着时每 2 秒自动刷新 */
let logTimer = null;
async function loadDeviceLogs() {
  try {
    const r = await fetch('/api/logs', { cache: 'no-store' });
    const text = await r.text();
    const box = $('logText');
    const atBottom = box.scrollHeight - box.scrollTop - box.clientHeight < 30;  // 判断原本是否停在底部 | — | → 决定是否跟随滚到底
    box.textContent = text || '（设备暂无日志）';
    if (atBottom) box.scrollTop = box.scrollHeight;
  } catch (e) {
    $('logText').textContent = '网关暂时不可达，稍后自动重试…';
  }
}
function toggleLogModal(open) {
  $('logModal').classList.toggle('hide', !open);
  clearInterval(logTimer); logTimer = null;
  if (open) {
    loadDeviceLogs();
    logTimer = setInterval(loadDeviceLogs, 2000);
  }
}
$('btnLogs').onclick = () => toggleLogModal(true);
$('btnLogClose').onclick = () => toggleLogModal(false);
$('btnLogRefresh').onclick = loadDeviceLogs;
$('logModal').onclick = e => { if (e.target === $('logModal')) toggleLogModal(false); };

document.addEventListener('keydown', e => {
  if (e.key === 'Escape' && !$('logModal').classList.contains('hide')) { toggleLogModal(false); return; } // ESC 关闭日志弹窗
  if (e.target && /INPUT|TEXTAREA|SELECT/.test(e.target.tagName)) return;
  if (e.key === 'f') toggleFullscreen();   // 快捷键 F：全屏
  if (e.key === 's') snapshot();           // 快捷键 S：截图
  if (e.key === 'c') toggleClean();        // 快捷键 C：清屏
});

/* 录像回放列表状态：lastSegs=当前已完成段，selected=已勾选段名，recKey=列表指纹（避免无变化时重建DOM） */
let lastSegs = [], selected = new Set(), recKey = '';
const segState = { enabled: true };

/* 生成录像段的时间标签 MM-DD HH:MM:SS */
function fmtSegTime(sec) {
  const d = new Date(sec * 1000);
  const p = n => String(n).padStart(2, '0');
  return `${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`;
}

/* 同步“全选”复选框的勾选/半选状态 */
function syncChkAll() {
  const all = $('chkAll');
  const total = lastSegs.length;
  const sel = lastSegs.filter(s => selected.has(s.name)).length;
  all.checked = total > 0 && sel === total;
  all.indeterminate = sel > 0 && sel < total;
}

/* 新标签页打开某段回放（回放关闭时由服务端 403 拒绝，前端先拦一下） */
function openPlayback(name) {
  if (!segState.enabled) return;
  window.open('/playback?name=' + encodeURIComponent(name), '_blank');
}

/* 按段列表渲染横向回放卡片（缩略图 + 勾选 + 时间/大小） */
function renderSegList(segs) {
  const box = $('segList');
  box.innerHTML = '';
  if (!segs.length) {
    box.innerHTML = '<div class="seg-empty">暂无录像</div>';
    syncChkAll();
    return;
  }
  for (const s of segs) {
    const item = document.createElement('div');
    item.className = 'seg-item' + (selected.has(s.name) ? ' sel' : '');

    const chkWrap = document.createElement('label');
    chkWrap.className = 'seg-check';
    chkWrap.title = '选择此段';
    const cb = document.createElement('input');
    cb.type = 'checkbox';
    cb.checked = selected.has(s.name);
    cb.onchange = () => {
      if (cb.checked) selected.add(s.name); else selected.delete(s.name);
      item.classList.toggle('sel', cb.checked);
      syncChkAll();  // 勾选变化 | 段名集合 | → 更新全选/半选态
    };
    chkWrap.appendChild(cb);

    const thumb = document.createElement('button');
    thumb.className = 'seg-thumb';
    thumb.title = '点击回放此段';
    const im = document.createElement('img');
    im.loading = 'lazy';
    im.alt = '';
    im.src = '/thumb/' + encodeURIComponent(s.name);  // 取该段缩略图 | 段名 | → 显示画面预览
    const play = document.createElement('span');
    play.className = 'seg-play';
    thumb.append(im, play);
    thumb.onclick = () => openPlayback(s.name);

    const info = document.createElement('div');
    info.className = 'seg-info';
    const tm = document.createElement('span');
    tm.className = 'seg-time';
    tm.textContent = fmtSegTime(s.start);
    const sz = document.createElement('span');
    sz.className = 'seg-size';
    sz.textContent = `${(s.size / 1048576).toFixed(1)} MB`;
    info.append(tm, sz);

    item.append(chkWrap, thumb, info);
    item.onclick = e => {  // 点击卡片空白处也进入回放 | 非勾选框区域 | → 新标签打开
      if (e.target.closest('.seg-check')) return;
      openPlayback(s.name);
    };
    box.appendChild(item);
  }
  syncChkAll();
}

/* 刷新录像段列表、存储占用与回放开关状态（列表指纹不变时不重建DOM） */
async function refreshRecordings() {
  try {
    const r = await fetch('/api/recordings', { cache: 'no-store' });
    const d = await r.json();
    const segs = d.segments || [];
    const enabled = !!d.playback_enabled;
    segState.enabled = enabled;
    $('sRec').textContent = `${(d.used_bytes / 1048576).toFixed(1)} / ${Math.round(d.limit_bytes / 1048576)} MB`;
    $('recBar').style.width = `${Math.min(100, d.limit_bytes ? (d.used_bytes / d.limit_bytes) * 100 : 0).toFixed(1)}%`;  // 存储占用进度条 | 已用/上限 | → 直观展示剩余空间
    $('sRecLast').textContent = segs.length ? `${segs.length} 段` : '暂无录像';
    $('pbSwitch').checked = enabled;
    $('recCard').classList.toggle('pb-off', !enabled);  // 只影响回放按钮样式 | 勾选/删除保持可用
    $('btnDelSel').disabled = !segs.length;  // 清除按钮只跟“有没有段”有关 | 与回放开关无关
    $('btnDelAll').disabled = !segs.length;
    $('chkAll').disabled = !segs.length;
    const key = `${enabled}|` + segs.map(s => `${s.name}:${s.size}:${s.mtime}:${s.has_thumb ? 1 : 0}`).join(',');
    if (key === recKey) return;
    recKey = key;
    lastSegs = segs;
    const alive = new Set(segs.map(s => s.name));
    for (const n of [...selected]) if (!alive.has(n)) selected.delete(n);
    renderSegList(segs);
  } catch (e) { /* 网关暂不可达时保持上一状态 */ }
}

/* 回放开关切换：POST /api/playback 持久化到网关 */
$('pbSwitch').onchange = async e => {
  const enabled = e.target.checked;
  try {
    const r = await fetch('/api/playback', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ enabled }),
    });  // 下发回放开关 | enabled=true/false | → 关后 /playback 返回 403
    const d = await r.json();
    if (!d.ok) throw new Error('rejected');
    recKey = '';
    refreshRecordings();
  } catch (err) {
    e.target.checked = !enabled;  // 失败回滚开关 | 恢复原状态 | → 避免显示与实际不符
  }
};

/* 全选/取消全选当前所有已完成段 */
$('chkAll').onchange = e => {
  for (const s of lastSegs) {
    if (e.target.checked) selected.add(s.name); else selected.delete(s.name);
  }
  renderSegList(lastSegs);
};

/* 调删除接口并刷新列表；成功后清空勾选集合 */
async function deleteSegments(body) {
  try {
    const r = await fetch('/api/recordings/delete', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body),
    });  // 删除录像段 | names 或 all | → 服务端跳过正在写的段
    const d = await r.json();
    if (!d.ok) throw new Error(d.error || 'delete failed');
    selected.clear();
    recKey = '';
    await refreshRecordings();
  } catch (err) {
    alert('清除失败：' + err.message);
  }
}

$('btnDelSel').onclick = () => {
  const names = [...selected];
  if (!names.length) { alert('请先勾选要清除的录像段'); return; }
  if (!confirm(`确定清除选中的 ${names.length} 段录像？删除后不可恢复。`)) return;
  deleteSegments({ names });
};

$('btnDelAll').onclick = () => {
  if (!lastSegs.length) return;
  if (!confirm(`确定清除全部 ${lastSegs.length} 段录像？删除后不可恢复。`)) return;
  deleteSegments({ all: true });
};

const overlay = $('overlay');
const octx = overlay.getContext('2d');

/* 在画面上叠加 YOLO 检测框（中文标签，坐标按原图像素等比映射到画布） */
function drawDetections(items) {
  const stage = $('stage');
  const cw = stage.clientWidth, ch = stage.clientHeight;
  if (overlay.width !== cw || overlay.height !== ch) { overlay.width = cw; overlay.height = ch; }
  octx.clearRect(0, 0, cw, ch);
  if (items.length && img.naturalWidth) {
    const s = Math.min(cw / img.naturalWidth, ch / img.naturalHeight);
    const ox = (cw - img.naturalWidth * s) / 2, oy = (ch - img.naturalHeight * s) / 2;
    octx.font = '13px system-ui, "Microsoft YaHei", sans-serif';
    for (const it of items) {
      const [bx, by, bw, bh] = it.box;
      const x = ox + bx * s, y = oy + by * s, w = bw * s, h = bh * s;
      octx.strokeStyle = '#22d3ee';
      octx.lineWidth = 2;
      octx.strokeRect(x, y, w, h);
      const label = `${it.zh || it.name} ${Math.round(it.conf * 100)}%`;  // 中文类别名 + 置信度
      const tw = octx.measureText(label).width + 10;
      octx.fillStyle = 'rgba(2,6,15,.78)';
      octx.fillRect(x, Math.max(0, y - 20), tw, 20);
      octx.fillStyle = '#22d3ee';
      octx.fillText(label, x + 5, Math.max(13, y - 6));
    }
  }
}

/* 轮询 /api/detections：更新检测框与侧栏中文摘要 */
async function pollDetections() {
  try {
    const r = await fetch('/api/detections', { cache: 'no-store' });
    const d = await r.json();
    if (!d.enabled) { $('sDet').textContent = '未启用'; return; }
    const items = d.items || [];
    if (!document.body.classList.contains('clean')) drawDetections(items);  // 清屏时不画检测框
    if (!items.length) { $('sDet').textContent = `无目标 · ${Math.round(d.latency_ms)}ms`; return; }
    const cnt = {};
    for (const it of items) { const k = it.zh || it.name; cnt[k] = (cnt[k] || 0) + 1; }
    $('sDet').textContent = Object.entries(cnt).map(([k, v]) => `${k}×${v}`).join(' ') + ` · ${Math.round(d.latency_ms)}ms`;  // 侧栏显示中文类别计数
  } catch (e) { /* 检测接口暂不可达时保持上一状态 */ }
}

/* 初始化：时钟、清屏记忆、视频流、状态与检测轮询、录像列表 */
$('gwPage').textContent = location.host || '--';
try {
  if (localStorage.getItem('camClean') === '1' || new URLSearchParams(location.search).get('clean') === '1') toggleClean(true);  // 恢复清屏状态或支持 ?clean=1 直达清屏
} catch (e) {}
tickClock();
setInterval(tickClock, 1000);
connect();
pollStatus();
setInterval(pollStatus, 1000);
refreshRecordings();
setInterval(refreshRecordings, 5000);
pollDetections();
setInterval(pollDetections, 1000);
