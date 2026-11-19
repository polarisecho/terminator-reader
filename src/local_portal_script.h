R"JS(
(() => {
  const byId = id => document.getElementById(id);
  const postHeaders = {'X-Reader-Portal': '1', 'Content-Type': 'application/json'};
  const cache = new Map();
  const images = new Map();
  const cloudLink = 'https://editor.example.invalid/';
  let device, phoneSync = '', design = 'boot', activeTab = 'wifi', renderId = 0;
  let wifiSubmitting = false, cloudJob = null;
  let settingsLoading = false;

  function element(tag, value, className) {
    const node = document.createElement(tag);
    if (value !== undefined) node.textContent = value;
    if (className) node.className = className;
    return node;
  }
  function button(text, action, className = 'secondary') {
    const node = element('button', text, className);
    node.type = 'button';
    node.onclick = action;
    return node;
  }
  function feedback(node, text, error = false) {
    node.textContent = text;
    node.classList.toggle('error', error);
  }
  async function request(url, options) {
    const response = await fetch(url, {cache: 'no-store', ...options});
    if (!response.ok) throw new Error(await response.text() || '请求失败');
    return response;
  }
  const get = async url => (await request(url)).json();
  const post = (url, data) => request(url, {
    method: 'POST', headers: postHeaders, body: JSON.stringify(data)
  });
  function timeString(minutes) {
    return [Math.floor(minutes / 60), minutes % 60].map(n => String(n).padStart(2, '0')).join(':');
  }
  function dateString(day) { return new Date(day * 86400000).toISOString().slice(0, 10); }

  async function refreshDevice() {
    try {
      const wasOffline = device?.offline;
      device = await get('/portal/state');
      byId('link-mode').textContent = (device.hotspot ? '设备热点' : '局域网') + (device.offline ? ' · 离线' : '');
      if (device.hotspot && !phoneSync) {
        phoneSync = '正在用手机时间校准';
        try {
          await post('/portal/time', {utc: Math.floor(Date.now() / 1000)});
          phoneSync = '已用手机时间校准';
          device.clock = Math.floor(Date.now() / 1000) + 28800;
        } catch (error) { phoneSync = error.message || '手机校时失败'; }
      }
      const source = device.hotspot ? phoneSync : device.ntpSynced ? '已网络授时' :
        device.ntpPending ? '正在网络授时' : '网络授时未成功';
      const clock = device.clock ? timeString(Math.floor(device.clock / 60) % 1440) + ' · ' : '';
      byId('clock-status').textContent = clock + source;
      byId('wifi-current').textContent = device.connected ? '已连接 ' + device.ssid + ' · ' + device.ip : '阅读器尚未连接路由器';
      byId('wifi-help').textContent = device.hotspot ? '连接后可继续使用热点，也可改用阅读器显示的局域网地址。' :
        '切换 Wi-Fi 后，请在新网络中打开阅读器显示的地址。';
      if (wifiSubmitting || device.connection !== 'idle') {
        let message = '';
        if (device.connection === 'connecting') message = '正在连接 Wi-Fi…';
        if (device.connection === 'connected') message = '已连接并保存 Wi-Fi。';
        if (device.connection === 'failed') message = '连接超时，请检查 Wi-Fi 名称和密码。';
        if (device.connection === 'saveFailed') message = '已连接 Wi-Fi，但配置写入失败，请重试。';
        if (message) feedback(byId('wifi-feedback'), message, ['failed', 'saveFailed'].includes(device.connection));
        if (message && device.connection !== 'connecting') wifiSubmitting = false;
      }
      if (cloudJob) {
        if (device.cloudBusy) feedback(cloudJob.message, device.cloudStatus || '正在同步…');
        else {
          const finished = cloudJob;
          cloudJob = null;
          if (finished.page === 'alarm') await reloadVersion('background');
          await reloadVersion(finished.page);
          if (activeTab === 'design') await showDesign(device.cloudStatus);
        }
      } else if (wasOffline !== undefined && wasOffline !== device.offline && activeTab === 'design') {
        await showDesign();
      }
    } catch {
      byId('link-mode').textContent = '连接中断';
      byId('clock-status').textContent = '等待重新连接';
      if (wifiSubmitting) feedback(byId('wifi-feedback'), '请连接目标 Wi-Fi，或按阅读器屏幕提示重新打开网页。');
    }
  }

  byId('wifi-form').addEventListener('submit', async event => {
    event.preventDefault();
    const form = event.currentTarget, submit = form.querySelector('button');
    submit.disabled = true;
    wifiSubmitting = true;
    feedback(byId('wifi-feedback'), '正在提交…');
    try {
      const response = await fetch('/save', {
        method: 'POST',
        headers: {'X-Reader-Portal': '1'},
        body: new URLSearchParams(new FormData(form))
      });
      if (![200, 202].includes(response.status)) throw new Error('无法提交，请检查 Wi-Fi 名称和密码。');
      form.elements.password.value = '';
      await refreshDevice();
    } catch (error) {
      feedback(byId('wifi-feedback'), error.message, true);
    } finally { submit.disabled = false; }
  });

  function setTab(tab) {
    activeTab = tab;
    document.querySelectorAll('[role=tab]').forEach(node => {
      const selected = node.getAttribute('aria-controls') === tab;
      node.setAttribute('aria-selected', selected);
      byId(node.getAttribute('aria-controls')).hidden = !selected;
    });
    if (tab === 'design') showDesign();
    if (tab === 'settings') showSettings();
  }
  document.querySelectorAll('[role=tab]').forEach(node => {
    node.onclick = () => setTab(node.getAttribute('aria-controls'));
  });
  document.querySelectorAll('[data-design]').forEach(node => {
    node.onclick = () => { design = node.dataset.design; showDesign(); };
  });

  const endpoint = page => page === 'alarm' ? '/portal/alarm' :
    '/portal/cover?purpose=' + (page === 'background' ? 'alarm' : 'boot');
  function blankCover() {
    return {schema_version: 1, width: device.width, height: device.height, enabled: false, elements: []};
  }
  async function reloadVersion(page, discardDraft = false) {
    const data = await get(endpoint(page));
    const prior = cache.get(page);
    const draft = page === 'alarm'
      ? {enabled: data.local.revision ? data.local.enabled : true, alarms: data.local.alarms}
      : data.local.document || blankCover();
    const model = {data, draft, revision: data.local.revision, view: prior?.view || 'local'};
    if (prior?.dirty && !discardDraft) {
      model.draft = prior.draft;
      model.revision = prior.revision;
      model.dirty = true;
    }
    cache.set(page, model);
    return model;
  }
  function selectInput(items, value, change) {
    const node = element('select');
    for (const [key, text] of items) {
      const option = element('option', text);
      option.value = key;
      node.append(option);
    }
    node.value = value;
    node.onchange = () => change(node.value);
    return node;
  }
  function field(name, input, className = 'field') {
    const label = element('label', undefined, className);
    label.append(element('span', name), input);
    return label;
  }
  function checkbox(name, value, change, disabled) {
    const input = element('input');
    input.type = 'checkbox';
    input.checked = value;
    input.disabled = disabled;
    input.onchange = () => change(input.checked);
    const label = element('label', undefined, 'check');
    label.append(input, element('span', name));
    return label;
  }
  function inputField(type, value, change, disabled) {
    const input = element('input');
    input.type = type;
    input.value = value;
    input.disabled = disabled;
    input.oninput = () => change(input.value);
    return input;
  }

  const settingGroups = [
    ['系统与联网', [
      ['offline', '离线模式', null, '暂停 VP 绑定和云端同步。配网、传书、校时和本机编辑仍可用。'],
      ['autoSync', '退出本书后自动上传'],
      ['autoSleep', '自动省电'],
      ['sleepMinutes', '定时息屏', [0,1,5,10,15,30,60].map(n => [n, n ? n + ' 分钟' : '关闭'])],
      ['keepBootCover', '封面休眠保留画面'],
      ['alarmEnabled', '本机闹钟总开关'],
    ]],
    ['阅读', [
      ['font', '阅读字号', [[0,'正文 80 / 大字 100'],[1,'正文 60 / 大字 80'],[2,'正文 40 / 大字 60']],
        '下次打开书籍时生效。'],
      ['footerRight', '页脚右侧', [[0,'时间 / 阅读时间轮换'],[1,'时间'],[2,'阅读时间']]],
      ['footerCenter', '页脚中间', [[0,'总页码'],[1,'章节内页码'],[2,'总百分比'],[3,'章节百分比']]],
      ['dailyStats', '记录每日阅读时长'],
      ['hideShortRecords', '隐藏不足 5 分钟的阅读记录'],
    ]],
    ['图库', [
      ['galleryLayout', '列表样式', [[0,'文字'],[1,'小图'],[2,'大图']]],
      ['galleryLinear', '图片灰阶', [[1,'线性'],[0,'非线性色阶 1']]],
      ['galleryFullscreen', '默认图片大小', [[0,'原大小'],[1,'全屏']]],
      ['galleryNames', '显示文件名'],
      ['galleryDither', 'Floyd–Steinberg 抖动'],
      ['galleryRefreshThumbnails', '修改图片时更新缩略图'],
    ]],
  ];

  function settingCard(title, entries, values) {
    const card = element('section', undefined, 'card stack');
    const controls = element('div', undefined, 'setting-controls');
    const message = element('p', '', 'feedback');
    message.setAttribute('role', 'status');
    for (const [key, label, options, note] of entries) {
      const change = async value => {
        const input = control.querySelector('input,select');
        input.disabled = true;
        feedback(message, '正在保存「' + label + '」…');
        try {
          await post('/portal/settings', {setting: key, value: Number(value)});
          values[key] = Number(value);
          feedback(message, '已保存「' + label + '」。');
          if (key === 'offline') await refreshDevice();
          if (key === 'alarmEnabled' && cache.has('alarm')) cache.get('alarm').data.master = !!value;
        } catch (error) {
          if (options) input.value = values[key];
          else input.checked = !!values[key];
          feedback(message, error.message, true);
        } finally { input.disabled = false; }
      };
      const control = options
        ? field(label, selectInput(options, values[key], change))
        : checkbox(label, !!values[key], change);
      const row = element('div');
      row.append(control);
      if (note) row.append(element('small', note));
      controls.append(row);
    }
    card.append(element('h2', title), controls, message);
    return card;
  }

  function maintenanceCard() {
    const card = element('section', undefined, 'card');
    const message = element('p', '', 'feedback');
    message.setAttribute('role', 'status');
    card.append(element('h2', '存储维护'));
    const operations = [
      ['galleryOverrides','清空单图设置','恢复单张图片的旋转、灰阶、大小和抖动为图库默认值。','恢复'],
      ['caches','清空缓存','清理主书架、S2、图库和封面的可重新生成缓存。','清空'],
      ['s2','清除 S2 内容','永久删除 S2 的待看、书架、完成三栏中所有 TXT 和 EPUB 及 S2 缓存。保留阅读进度和书签。','删除'],
    ];
    for (const [operation, title, detail, action] of operations) {
      const row = element('div', undefined, 'maintenance-row' + (operation === 's2' ? ' danger' : ''));
      const text = element('div');
      text.append(element('h3', title), element('small', detail));
      const trigger = button(action, async () => {
        if (!window.confirm(title + '？\n' + detail)) return;
        const buttons = card.querySelectorAll('button');
        buttons.forEach(node => { node.disabled = true; });
        feedback(message, '正在执行「' + title + '」…');
        try {
          await post('/portal/maintenance', {operation, confirmed: true});
          feedback(message, '「' + title + '」已完成。');
        } catch (error) { feedback(message, error.message, true); }
        finally { buttons.forEach(node => { node.disabled = false; }); }
      });
      trigger.setAttribute('aria-label', title);
      row.append(text, trigger);
      card.append(row);
    }
    card.append(message);
    return card;
  }

  async function showSettings() {
    if (settingsLoading) return;
    settingsLoading = true;
    const target = byId('settings-content');
    try {
      const values = await get('/portal/settings');
      target.replaceChildren(...settingGroups.map(([title,entries]) => settingCard(title, entries, values)), maintenanceCard());
    } catch (error) {
      target.replaceChildren(element('p', error.message, 'error'), button('重新读取设置', showSettings));
    } finally { settingsLoading = false; }
  }

  function versionPanel(page, model, message) {
    const panel = element('section', undefined, 'card version');
    const {data} = model;
    const label = key => (key === 'local' ? '本机版' : '云端版') +
      (data[key].revision ? ' · v' + data[key].revision : ' · 尚无版本');
    const viewing = selectInput([['local', label('local')], ['cloud', label('cloud')]], model.view, value => {
      model.view = value;
      showDesign();
    });
    const source = selectInput([['local', '使用本机版'], ['cloud', '使用云端版']], data.useLocal ? 'local' : 'cloud', async value => {
      source.disabled = true;
      try {
        await post('/portal/source', {section: page === 'boot' ? 'boot' : 'alarm', local: value === 'local'});
        for (const [key, other] of cache) if ((key === 'boot') === (page === 'boot')) other.data.useLocal = value === 'local';
        feedback(message, '已切换使用版本。');
      } catch (error) {
        source.value = data.useLocal ? 'local' : 'cloud';
        feedback(message, error.message, true);
      } finally { source.disabled = false; }
    });
    const grid = element('div', undefined, 'fields');
    grid.append(field('查看版本', viewing), field('阅读器使用', source));
    const actions = element('div', undefined, 'actions');
    const pull = button('同步云端版', async () => {
      pull.disabled = true;
      try {
        await post('/portal/cloud?purpose=' + (page === 'boot' ? 'boot' : 'alarm'), {});
        cloudJob = {page: page === 'boot' ? 'boot' : 'alarm', message};
        feedback(message, '正在同步云端版…');
      } catch (error) {
        feedback(message, error.message, true);
        pull.disabled = false;
      }
    });
    pull.disabled = !!cloudJob;
    const link = element('a', '打开云端编辑器');
    link.href = cloudLink;
    link.target = '_blank';
    link.rel = 'noopener noreferrer';
    if (device?.offline) actions.append(element('small', '离线模式已开启，可查看已缓存的云端版。'));
    else actions.append(pull, link);
    const canCopy = page === 'alarm' ? data.cloud.revision > 0 : !!data.cloud.document;
    if (model.view === 'cloud' && canCopy) actions.append(button('复制为本机草稿', () => {
      if (model.dirty && !window.confirm('用云端版替换未保存的本机草稿？')) return;
      const original = page === 'alarm' ? {enabled: data.cloud.enabled, alarms: data.cloud.alarms} : data.cloud.document;
      model.draft = JSON.parse(JSON.stringify(original));
      model.dirty = true;
      model.view = 'local';
      showDesign('已复制到本机草稿，可继续编辑后保存。');
    }));
    panel.append(grid, actions, message);
    if (page === 'background') panel.append(element('small', '闹钟背景与闹钟使用同一版本。'));
    return panel;
  }

  function saveButton(page, model, message, extraValidation) {
    const save = button('保存本机版', async () => {
      try {
        extraValidation?.();
        save.disabled = true;
        const data = page === 'alarm' ? {...model.draft} : {document: model.draft};
        await post(endpoint(page), {revision: model.revision, ...data});
        await reloadVersion(page, true);
        if (design === page) showDesign('本机版已保存。');
      } catch (error) {
        feedback(message, error.message, true);
      } finally { save.disabled = false; }
    }, '');
    const discard = button('重新读取', async () => {
      if (model.dirty && !window.confirm('放弃当前未保存的修改？')) return;
      try {
        await reloadVersion(page, true);
        if (design === page) showDesign();
      } catch (error) { feedback(message, error.message, true); }
    });
    const row = element('div', undefined, 'actions');
    row.append(save, discard);
    return row;
  }

  async function coverImage(asset) {
    const response = await request('/portal/image?id=' + encodeURIComponent(asset));
    const blob = await response.blob();
    if (blob.type === 'application/octet-stream') {
      const buffer = await blob.arrayBuffer();
      const bytes = new Uint8Array(buffer);
      if (bytes.length < 12 || String.fromCharCode(...bytes.subarray(0, 4)) !== 'RG04')
        throw new Error('图片格式无效');
      const header = new DataView(buffer);
      const width = header.getUint32(4, true), height = header.getUint32(8, true);
      if (!width || !height || width > 4096 || height > 4096 ||
          bytes.length !== 12 + Math.ceil(width * height / 2)) throw new Error('图片尺寸无效');
      const canvas = element('canvas');
      canvas.width = width;
      canvas.height = height;
      const context = canvas.getContext('2d'), pixels = context.createImageData(width, height);
      for (let i = 0; i < width * height; i++) {
        const gray = ((bytes[12 + (i >> 1)] >> (i % 2 ? 0 : 4)) & 15) * 17;
        const offset = i * 4;
        pixels.data[offset] = pixels.data[offset + 1] = pixels.data[offset + 2] = gray;
        pixels.data[offset + 3] = 255;
      }
      context.putImageData(pixels, 0, 0);
      return canvas;
    }
    return createImageBitmap(blob);
  }

  function drawCover(canvas, document) {
    const context = canvas.getContext('2d');
    const {width, height} = document;
    const scale = 520 / width;
    canvas.width = 520;
    canvas.height = Math.round(height * scale);
    context.scale(scale, scale);
    context.fillStyle = 'white';
    context.fillRect(0, 0, width, height);
    for (const row of document.elements) {
      const gray = row.color === 'gray' ? Math.max(0, Math.min(15, row.gray)) * 17 : row.color === 'white' ? 255 : 0;
      context.save();
      context.fillStyle = context.strokeStyle = 'rgb(' + [gray, gray, gray].join(',') + ')';
      if (row.color === 'invert') {
        context.globalCompositeOperation = 'difference';
        context.fillStyle = context.strokeStyle = 'white';
      }
      context.lineWidth = row.stroke || 1;
      if (row.type === 'text' || row.type === 'time') {
        const lines = (row.type === 'time' ? row.style === 'chinese' ? '零八:零八' : '08:08' : row.text).split('\n');
        context.translate(row.x, row.y);
        context.rotate((row.rotation || 0) * Math.PI / 180);
        context.font = row.font_size + 'px ' + (row.font === 'chinese2' ? 'sans-serif' : 'serif');
        const box = row.text_width || Math.max(...lines.map(line => row.vertical
          ? Array.from(line).length * row.font_size : context.measureText(line).width));
        const offset = size => row.align === 'center' ? (box - size) / 2 : row.align === 'right' ? box - size : 0;
        lines.forEach((line, i) => {
          if (row.vertical) {
            const glyphs = Array.from(line), top = offset(glyphs.length * row.font_size);
            glyphs.forEach((glyph, j) => context.fillText(glyph, -i * row.font_size, top + j * row.font_size));
          } else context.fillText(line, offset(context.measureText(line).width), i * row.font_size);
        });
      } else if (row.type === 'image') {
        if (!images.has(row.asset) && row.asset) {
          const record = {image: null, waiting: new Map()};
          images.set(row.asset, record);
          coverImage(row.asset).then(image => { record.image = image; }).catch(() => {}).finally(() => {
            for (const [preview, cover] of record.waiting) {
              if (preview.isConnected) drawCover(preview, cover);
            }
            record.waiting.clear();
            record.waiting = null;
          });
        }
        const record = images.get(row.asset);
        if (record?.image) {
          context.filter = 'grayscale(1)';
          context.drawImage(record.image, row.x, row.y, row.width, row.height);
        } else record?.waiting?.set(canvas, document);
      } else if (row.type === 'rect') {
        if (row.fill) context.fillRect(row.x, row.y, row.width, row.height);
        else context.strokeRect(row.x, row.y, row.width, row.height);
      } else if (row.type === 'line') {
        context.beginPath(); context.moveTo(row.x, row.y); context.lineTo(row.x2, row.y2); context.stroke();
      } else if (row.type === 'circle') {
        context.beginPath(); context.arc(row.x, row.y, Math.max(0, row.radius), 0, Math.PI * 2);
        if (row.fill) context.fill(); else context.stroke();
      }
      context.restore();
    }
  }

  async function uploadImage(file, maxWidth, maxHeight) {
    const url = URL.createObjectURL(file);
    try {
      const image = new Image();
      image.src = url;
      await image.decode();
      const scale = Math.min(1, maxWidth / image.naturalWidth, maxHeight / image.naturalHeight);
      const canvas = element('canvas');
      canvas.width = Math.max(1, Math.round(image.naturalWidth * scale));
      canvas.height = Math.max(1, Math.round(image.naturalHeight * scale));
      const context = canvas.getContext('2d');
      context.fillStyle = 'white';
      context.fillRect(0, 0, canvas.width, canvas.height);
      context.drawImage(image, 0, 0, canvas.width, canvas.height);
      const blob = await new Promise(resolve => canvas.toBlob(resolve, 'image/jpeg', 0.91));
      if (!blob || blob.size > 4 * 1024 * 1024) throw new Error('图片转换失败或超过 4 MB。');
      const response = await request('/portal/image', {
        method: 'POST', headers: {'X-Reader-Portal': '1', 'Content-Type': 'application/octet-stream'}, body: blob
      });
      return {asset: await response.text(), width: canvas.width, height: canvas.height};
    } finally { URL.revokeObjectURL(url); }
  }

  function coverEditor(page, model, message) {
    const editable = model.view === 'local';
    const document = editable ? model.draft : model.data.cloud.document || blankCover();
    const stage = element('div', undefined, 'stage');
    const preview = element('div', undefined, 'preview');
    const canvas = element('canvas');
    canvas.setAttribute('aria-label', '灰阶构图预览');
    preview.append(canvas, element('small', document.width + ' × ' + document.height + ' · 灰阶预览'));
    const panel = element('section', undefined, 'card stack');
    const layers = element('div', undefined, 'stack');
    const kinds = {text: '文字', time: '实时钟表', image: '图片', rect: '矩形', line: '线条', circle: '圆形'};
    const mark = () => { model.dirty = true; drawCover(canvas, document); };
    panel.append(checkbox('启用自定义画面', document.enabled, value => {
      document.enabled = value; mark();
    }, !editable));
    if (editable) {
      const add = element('div', undefined, 'actions');
      const options = Object.entries(kinds).filter(([key]) => key !== 'image' && (key !== 'time' || page === 'background'));
      const choose = selectInput(options, 'text', () => {});
      choose.setAttribute('aria-label', '新图层类型');
      const [x, y] = [Math.round(document.width / 10), Math.round(document.height / 8)];
      const append = row => {
        if (document.elements.length >= 32) throw new Error('最多 32 个图层。');
        document.elements.push(row);
        document.enabled = true;
        mark();
        showDesign();
      };
      add.append(choose, button('添加图层', () => {
        try {
          const defaults = {
            text: {text: '晨昏线', font_size: 96, font: 'auto'},
            time: {style: 'digits', font_size: 224, font: 'auto'},
            rect: {width: 480, height: 300, stroke: 1, fill: true, color: 'gray', gray: 13},
            line: {x2: document.width - x, y2: y, stroke: 1},
            circle: {radius: 150, stroke: 1, fill: false}
          };
          append({type: choose.value, x, y, ...defaults[choose.value]});
        } catch (error) { feedback(message, error.message, true); }
      }));
      const file = inputField('file', '', async () => {
        if (!file.files[0]) return;
        file.disabled = true;
        feedback(message, '正在处理并发送图片…');
        try {
          if (document.elements.length >= 32) throw new Error('最多 32 个图层。');
          append({type: 'image', x: 0, y: 0, ...await uploadImage(file.files[0], document.width, document.height)});
        } catch (error) { feedback(message, error.message, true); }
        finally { file.disabled = false; file.value = ''; }
      });
      file.accept = 'image/jpeg,image/png';
      panel.append(add, field('添加 JPG 或 PNG 图层', file));
    }
    for (const [index, row] of document.elements.entries()) {
      const details = element('details', undefined, 'editor-row');
      details.open = index === document.elements.length - 1;
      details.append(element('summary', kinds[row.type] || row.type));
      const fields = element('div', undefined, 'fields');
      const change = (key, value) => { row[key] = value; mark(); };
      const num = (key, title, minimum, maximum) => {
        const input = inputField('number', row[key] ?? 0, value => change(key, Number(value)), !editable);
        input.min = minimum; input.max = maximum; input.step = 1;
        fields.append(field(title, input));
      };
      const choice = (key, title, options, fallback) => {
        const input = selectInput(options, row[key] ?? fallback, value => {
          change(key, value);
          if (key === 'color') { if (value === 'gray' && row.gray === undefined) row.gray = 8; showDesign(); }
        });
        input.disabled = !editable;
        fields.append(field(title, input));
      };
      num('x', '横向位置', -16384, 16384);
      num('y', '纵向位置', -16384, 16384);
      if (row.type === 'text') {
        const text = element('textarea');
        text.value = row.text;
        text.rows = 2;
        text.disabled = !editable;
        text.oninput = () => change('text', text.value);
        fields.append(field('文字内容', text, 'field wide'));
      }
      if (row.type === 'text' || row.type === 'time') {
        num('font_size', '字号', 8, 512);
        choice('font', '字体', [['auto','自动'],['chinese1','中文一'],['chinese2','中文二'],['english','英文']], 'auto');
        if (row.type === 'time') choice('style', '时钟样式', [['digits','数字'],['chinese','中文数字']], 'digits');
        num('text_width', '文字宽度（0 为不限）', 0, 8192);
        choice('align', '对齐', [['left','左对齐'],['center','居中'],['right','右对齐']], 'left');
        const angles = selectInput([0,90,180,270].map(angle => [angle, angle + '°']),
          row.rotation || 0, value => change('rotation', Number(value)));
        angles.disabled = !editable;
        fields.append(field('旋转', angles), checkbox('竖排文字', row.vertical, value => change('vertical', value), !editable));
      }
      if (row.type === 'rect' || row.type === 'image') {
        num('width', '宽度', 1, 8192); num('height', '高度', 1, 8192);
      }
      if (row.type === 'line') { num('x2', '线尾横坐标', -16384, 16384); num('y2', '线尾纵坐标', -16384, 16384); }
      if (row.type === 'circle') num('radius', '半径', 1, 4096);
      if (row.type === 'rect' || row.type === 'circle') {
        num('stroke', '边线宽度', 1, 16);
        fields.append(checkbox('实心填充', row.fill, value => change('fill', value), !editable));
      }
      if (row.type !== 'image') {
        choice('color', '颜色', [['black','黑'],['white','白'],['gray','灰'],['invert','反色']], 'black');
        if (row.color === 'gray') num('gray', '灰阶（0 黑，15 白）', 0, 15);
      }
      details.append(fields);
      if (editable) {
        const actions = element('div', undefined, 'actions');
        const move = (delta) => {
          [document.elements[index], document.elements[index + delta]] = [document.elements[index + delta], row];
          mark(); showDesign();
        };
        const back = button('下移一层', () => move(-1));
        const front = button('上移一层', () => move(1));
        back.disabled = index === 0;
        front.disabled = index + 1 === document.elements.length;
        actions.append(back, front, button('删除', () => { document.elements.splice(index, 1); mark(); showDesign(); }));
        details.append(actions);
      }
      layers.append(details);
    }
    panel.append(layers);
    if (editable) panel.append(saveButton(page, model, message, () => {
      for (const row of document.elements) {
        if (row.type === 'text' && (!row.text.trim() || new TextEncoder().encode(row.text).length > 192))
          throw new Error('每个文字图层须填写 1 至 192 字节。');
      }
    }));
    drawCover(canvas, document);
    stage.append(preview, panel);
    return stage;
  }

  function alarmEditor(model, message) {
    const editable = model.view === 'local';
    const draft = editable ? model.draft : model.data.cloud;
    const panel = element('section', undefined, 'card stack');
    panel.append(checkbox('启用这版闹钟', draft.enabled, value => {draft.enabled = value; model.dirty = true;}, !editable));
    if (!model.data.master) panel.append(element('p', '阅读器的本机闹钟总开关已关闭。', 'muted'));
    for (const [index, alarm] of draft.alarms.entries()) {
      const row = element('div', undefined, 'alarm-row');
      const heading = element('div', undefined, 'row-title');
      heading.append(element('h3', '闹钟 ' + (index + 1)));
      const change = (key, value) => { alarm[key] = value; model.dirty = true; };
      if (editable) heading.append(button('移除', () => { draft.alarms.splice(index, 1); model.dirty = true; showDesign(); }));
      row.append(heading);
      const time = inputField('time', timeString(alarm.minutes), value => {
        const [h, m] = value.split(':').map(Number);
        change('minutes', value ? h * 60 + m : null);
      }, !editable);
      const repeat = selectInput([['weekly','每周重复'],['once','指定日期']], alarm.once_day !== 0 ? 'once' : 'weekly', value => {
        change('once_day', value === 'once' ? Math.floor((Date.now() + 28800000) / 86400000) : 0);
        change('weekdays', value === 'weekly' ? 127 : 0);
        showDesign();
      });
      repeat.disabled = !editable;
      const fields = element('div', undefined, 'fields');
      fields.append(field('时间（北京时间）', time), field('重复方式', repeat));
      if (alarm.once_day !== 0) {
        const date = inputField('date', alarm.once_day > 0 ? dateString(alarm.once_day) : '', value => {
          change('once_day', value ? Date.parse(value + 'T00:00:00Z') / 86400000 : -1);
        }, !editable);
        date.min = '2020-01-01'; date.max = '2099-12-31';
        fields.append(field('日期', date, 'field wide'));
      } else {
        const days = element('div', undefined, 'weekday wide');
        ['一','二','三','四','五','六','日'].forEach((day, i) => {
          const bit = 1 << i;
          days.append(checkbox('周' + day, !!(alarm.weekdays & bit), value => {
            change('weekdays', value ? alarm.weekdays | bit : alarm.weekdays & ~bit);
          }, !editable));
        });
        fields.append(days);
      }
      row.append(fields, checkbox('启用此闹钟', alarm.enabled, value => change('enabled', value), !editable));
      panel.append(row);
    }
    if (!draft.alarms.length) panel.append(element('p', '这版还没有闹钟。', 'muted'));
    if (editable) {
      const add = button('添加闹钟', () => {
        draft.alarms.push({minutes: 420, enabled: true, weekdays: 127, once_day: 0});
        model.dirty = true;
        showDesign();
      });
      add.disabled = draft.alarms.length >= 8;
      panel.append(add, saveButton('alarm', model, message, () => {
        if (draft.alarms.some(alarm => !Number.isInteger(alarm.minutes) ||
          alarm.once_day < 0 || !alarm.once_day && !alarm.weekdays)) throw new Error('请填写时间，并选择日期或重复星期。');
      }));
    }
    return panel;
  }

  async function showDesign(status = '') {
    const id = ++renderId, page = design;
    const target = byId('design-content');
    document.querySelectorAll('[data-design]').forEach(node => node.setAttribute('aria-pressed', node.dataset.design === page));
    try {
      if (!device) device = await get('/portal/state');
      if (!device.width || device.height < device.width) throw new Error('无法读取设备尺寸。');
      const model = cache.get(page) || await reloadVersion(page);
      if (id !== renderId) return;
      const message = element('p', status, 'feedback');
      message.setAttribute('role', 'status');
      if (cloudJob) cloudJob.message = message;
      target.replaceChildren(versionPanel(page, model, message),
        page === 'alarm' ? alarmEditor(model, message) : coverEditor(page, model, message));
    } catch (error) {
      if (id !== renderId) return;
      target.replaceChildren(element('p', error.message || '读取失败', 'error'), button('重新读取', () => showDesign()));
    }
  }

  if (location.hash === '#wifi') setTab('wifi');
  async function poll() {
    await refreshDevice();
    setTimeout(poll, 2500);
  }
  poll();
})();
)JS"
