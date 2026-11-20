R"JS(
(() => {
  const byId = id => document.getElementById(id);
  const postHeaders = {'X-Reader-Portal': '1', 'Content-Type': 'application/json'};
  const cache = new Map();
  const images = new Map();
  const weatherKinds = [
    ['weather_now', '当前天气'],
    ['weather_hourly', '小时趋势'],
    ['weather_daily', '逐日趋势'],
  ];
  const weatherLabels = Object.fromEntries(weatherKinds);
  const weatherLimits = {weather_hourly: [8, 24, '小时数'], weather_daily: [5, 7, '天数']};
  const layerPaints = [
    ['black', '黑色（无底）'], ['white', '白色（无底）'], ['invert', '反色'],
    ['black_bg', '黑底（白色内容）'], ['white_bg', '白底（黑色内容）'], ['gray', '灰色（无底）'],
  ];
  const cloudLink = 'https://editor.example.invalid/';
  let device, phoneSync = '', design = 'boot', activeTab = 'wifi', renderId = 0;
  let wifiSubmitting = false, cloudJob = null;
  let settingsLoading = false;
  let weatherInfo = null;
  let unbindSending = false, unbindRevision = null;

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

  function refreshAccount() {
    const trigger = byId('unbind-account'), hint = byId('account-hint');
    const message = byId('account-feedback');
    const bound = device.cloudBound;
    if (unbindRevision !== null && !device.cloudBusy && ((device.cloudRevision - unbindRevision) | 0) > 0) {
      unbindRevision = null;
      feedback(message, bound ? device.cloudStatus || '退出绑定失败，请重试。' : '已退出绑定。', bound);
    } else if (unbindRevision !== null && device.cloudBusy) {
      feedback(message, device.cloudStatus || '正在退出绑定…');
    }
    byId('account-status').textContent = bound ? device.cloudAccount || '已绑定 VP 账号' : '未绑定 VP 账号';
    trigger.hidden = !bound;
    trigger.disabled = unbindSending || unbindRevision !== null || device.offline || !device.connected || device.cloudBusy;
    hint.textContent = device.offline ? '关闭离线模式后可连接 VP。' :
      !bound ? '在阅读器上打开「传书与同步 → 登录状态」，即可扫码绑定。' :
      !device.connected ? '阅读器连接可上网的 Wi-Fi 后即可退出绑定。' :
      device.cloudBusy && unbindRevision === null ? '正在处理 VP 任务，完成后即可退出绑定。' : '';
    hint.hidden = !hint.textContent;
  }

  byId('unbind-account').onclick = async () => {
    if (!window.confirm('退出此阅读器的 VP 绑定？阅读历史会保留。')) return;
    const message = byId('account-feedback');
    unbindSending = true;
    refreshAccount();
    feedback(message, '正在退出绑定…');
    try {
      const response = await post('/portal/account/unbind', {confirm: true});
      if (response.status === 202) unbindRevision = (await response.json()).revision;
      else feedback(message, '已退出绑定。');
    } catch (error) { feedback(message, error.message, true); }
    finally {
      unbindSending = false;
      await refreshDevice();
    }
  };

  async function refreshDevice() {
    try {
      const wasOffline = device?.offline;
      const wasBound = device?.cloudBound;
      device = await get('/portal/state');
      const bindingChanged = wasBound !== undefined && wasBound !== device.cloudBound;
      if (bindingChanged) for (const model of cache.values()) model.refresh = true;
      refreshAccount();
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
      } else if (activeTab === 'design' && (bindingChanged || wasOffline !== undefined && wasOffline !== device.offline)) {
        await showDesign();
      }
    } catch {
      byId('link-mode').textContent = '连接中断';
      byId('clock-status').textContent = '等待重新连接';
      byId('unbind-account').disabled = true;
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
    if (tab === 'design') { weatherInfo = null; showDesign(); }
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
    const weather = weatherLocationPanel();
    target.replaceChildren(weather);
    try {
      const values = await get('/portal/settings');
      target.append(...settingGroups.map(([title,entries]) =>
        settingCard(title, entries, values)), maintenanceCard());
    } catch (error) {
      target.append(element('p', error.message, 'error'), button('重新读取设置', showSettings));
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
    const viewing = () => design === page || (page === 'background' && design === 'alarm');
    const save = button(page === 'background' ? '保存闹钟画面' : '保存本机版', async () => {
      try {
        extraValidation?.();
        save.disabled = true;
        const data = page === 'alarm' ? {...model.draft} : {document: model.draft};
        await post(endpoint(page), {revision: model.revision, ...data});
        await reloadVersion(page, true);
        if (viewing()) showDesign(page === 'background' ? '本机闹钟画面已保存。' : '本机版已保存。');
      } catch (error) {
        feedback(message, error.message, true);
      } finally { save.disabled = false; }
    }, '');
    const discard = button('重新读取', async () => {
      if (model.dirty && !window.confirm('放弃当前未保存的修改？')) return;
      try {
        await reloadVersion(page, true);
        if (viewing()) showDesign();
      } catch (error) { feedback(message, error.message, true); }
    });
    const row = element('div', undefined, 'actions');
    row.append(save, discard);
    return row;
  }

  function weatherLocationPanel() {
    const panel = element('details', undefined, 'card editor-row');
    const status = element('p', '正在读取天气地点…', 'feedback');
    status.setAttribute('role', 'status');
    const latitude = inputField('number', '', () => {});
    const longitude = inputField('number', '', () => {});
    latitude.step = longitude.step = 'any';
    latitude.min = -90; latitude.max = 90;
    longitude.min = -180; longitude.max = 180;
    const fields = element('div', undefined, 'fields');
    fields.append(field('纬度', latitude), field('经度', longitude));
    const actions = element('div', undefined, 'actions');
    const canLocate = window.isSecureContext && !!navigator.geolocation;
    const locate = button('使用手机定位', () => {
      locate.disabled = true;
      feedback(status, '正在定位…');
      navigator.geolocation.getCurrentPosition(({coords}) => {
        latitude.value = coords.latitude.toFixed(5);
        longitude.value = coords.longitude.toFixed(5);
        locate.disabled = false;
        feedback(status, '已填入坐标，请保存地点。');
      }, () => {
        locate.disabled = false;
        feedback(status, '无法获取手机位置，可手动输入经纬度。', true);
      }, {timeout: 8000});
    });
    locate.disabled = !canLocate;
    const stateLabels = {
      unset: '尚未配置地点', waiting: '地点已保存，等待阅读器联网取数',
      fetching: '正在取数', ready: '天气数据已更新', cached: '已有缓存',
      air_failed: '天气已更新，PM2.5 获取失败', forecast_failed: 'PM2.5 已更新，天气获取失败',
      fetch_failed: '获取天气失败', cache_failed: '取数成功，写入缓存失败',
      resource_failed: '暂时无法启动天气请求',
    };
    async function readStatus(fill = false) {
      const result = await get('/portal/weather');
      weatherInfo = result;
      if (fill && result.configured) {
        if (!latitude.value) latitude.value = result.latitude;
        if (!longitude.value) longitude.value = result.longitude;
      }
      const parts = [stateLabels[result.status] || '等待更新'];
      if (Number.isFinite(result.temperature_2m)) parts.push(result.temperature_2m + '°C');
      if (Number.isFinite(result.pm2_5)) parts.push('PM2.5 ' + result.pm2_5 + ' µg/m³');
      feedback(status, parts.join(' · '));
    }
    const save = button('保存地点', async () => {
      const lat = latitude.valueAsNumber, lon = longitude.valueAsNumber;
      if (!latitude.checkValidity() || !longitude.checkValidity() || !Number.isFinite(lat) || !Number.isFinite(lon)) {
        feedback(status, '请输入有效的纬度和经度。', true);
        return;
      }
      save.disabled = true;
      try {
        await post('/portal/weather', {latitude: lat, longitude: lon, refresh: true});
        await readStatus();
      } catch (error) { feedback(status, error.message, true); }
      finally { save.disabled = false; }
    });
    const refresh = button('刷新天气', async () => {
      refresh.disabled = true;
      try {
        await post('/portal/weather', {refresh: true});
        feedback(status, '已请求刷新。阅读器联网时更新。');
      } catch (error) { feedback(status, error.message, true); }
      finally { refresh.disabled = false; }
    });
    const clear = button('清除定位', async () => {
      clear.disabled = true;
      try {
        await post('/portal/weather', {enabled: false});
        latitude.value = longitude.value = '';
        await readStatus();
      } catch (error) { feedback(status, error.message, true); }
      finally { clear.disabled = false; }
    });
    actions.append(locate, save, refresh, button('查看状态', () => readStatus().catch(error =>
      feedback(status, error.message, true))), clear);
    panel.append(element('summary', '天气地点'), fields, actions, status);
    panel.append(element('small', '阅读器连上可上网的 Wi-Fi 后会更新天气。'),
      button('打开 Wi-Fi 配置', () => setTab('wifi')));
    if (!canLocate) panel.append(element('small', '此连接无法使用浏览器定位，可手动输入经纬度。'));
    panel.ontoggle = () => {
      if (panel.open) readStatus(true).catch(error => feedback(status, error.message, true));
    };
    return panel;
  }

  function drawWeatherPreview(context, row) {
    const {x, y, width, height, type} = row;
    const inset = Math.min(width, height) * 0.08;
    context.lineWidth = Math.max(4, height / 65);
    context.font = '600 ' + Math.round(height / 7) + 'px sans-serif';
    if (weatherInfo?.configured === false) {
      context.textAlign = 'center';
      context.fillText('暂无定位', x + width / 2, y + height * 0.43, width - 2 * inset);
      context.fillText('请在设备设置中配置', x + width / 2, y + height * 0.68, width - 2 * inset);
      return;
    }
    context.fillText(weatherLabels[type], x + inset, y + inset * 3, width - 2 * inset);
    if (type === 'weather_now') {
      context.fillText('气温 · 今日高低温 · PM2.5', x + inset, y + height * 0.65, width - 2 * inset);
      return;
    }
    const count = row.forecast_count || weatherLimits[type][0];
    context.fillText(count + (type === 'weather_daily' ? ' 天' : ' 小时'),
      x + width * 0.64, y + inset * 3, width * 0.3);
    for (const offset of type === 'weather_daily' ? [0, 0.24] : [0]) {
      if (offset) context.setLineDash([height / 32, height / 38]);
      context.beginPath();
      for (let i = 0; i < count; i++) {
        const value = 0.50 + 0.06 * Math.cos(i * 0.64);
        const xx = x + inset + i * (width - 2 * inset) / (count - 1);
        const yy = y + height * (value + offset);
        if (i) context.lineTo(xx, yy); else context.moveTo(xx, yy);
      }
      context.stroke();
    }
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

  function paintPreviewBackground(context, row, x, y, width, height) {
    if (row.background !== 'white' && row.background !== 'black') return;
    context.save();
    context.globalCompositeOperation = 'source-over';
    context.fillStyle = row.background;
    context.fillRect(x, y, width, height);
    context.restore();
  }

  function drawCoverText(context, row) {
    const lines = (row.type === 'time' ? row.style === 'chinese' ? '零八:零八' : '08:08' : row.text).split('\n');
    context.translate(row.x, row.y);
    context.rotate((row.rotation || 0) * Math.PI / 180);
    context.font = row.font_size + 'px ' + (row.font === 'chinese2' ? 'sans-serif' : 'serif');
    const box = row.text_width || Math.max(...lines.map(line => row.vertical
      ? Array.from(line).length * row.font_size : context.measureText(line).width));
    const offset = size => row.align === 'center' ? (box - size) / 2 : row.align === 'right' ? box - size : 0;
    const runs = [];
    lines.forEach((line, i) => {
      if (row.vertical) {
        const glyphs = Array.from(line), top = offset(glyphs.length * row.font_size);
        glyphs.forEach((glyph, j) => runs.push([glyph, -i * row.font_size, top + j * row.font_size]));
      } else runs.push([line, offset(context.measureText(line).width), i * row.font_size]);
    });
    if (row.background) {
      let left = Infinity, top = Infinity, right = -Infinity, bottom = -Infinity;
      for (const [text, x, y] of runs) {
        if (!text.trim()) continue;
        const m = context.measureText(text);
        left = Math.min(left, x - m.actualBoundingBoxLeft);
        right = Math.max(right, x + m.actualBoundingBoxRight);
        top = Math.min(top, y - m.actualBoundingBoxAscent);
        bottom = Math.max(bottom, y + m.actualBoundingBoxDescent);
      }
      if (left < right && top < bottom)
        paintPreviewBackground(context, row, left - 1, top - 1, right - left + 2, bottom - top + 2);
    }
    for (const [text, x, y] of runs) context.fillText(text, x, y);
  }

  function imagePreviewMask(record) {
    if (record.mask) return record.mask;
    const image = record.image;
    const scale = Math.min(1, 720 / Math.max(image.width, image.height));
    const canvas = element('canvas');
    canvas.width = Math.max(1, Math.round(image.width * scale));
    canvas.height = Math.max(1, Math.round(image.height * scale));
    const context = canvas.getContext('2d');
    context.drawImage(image, 0, 0, canvas.width, canvas.height);
    const pixels = context.getImageData(0, 0, canvas.width, canvas.height);
    const data = pixels.data;
    for (let i = 0; i < data.length; i += 4) {
      const gray = 0.299 * data[i] + 0.587 * data[i + 1] + 0.114 * data[i + 2];
      data[i + 3] *= (255 - gray) / 255;
      data[i] = data[i + 1] = data[i + 2] = 255;
    }
    context.putImageData(pixels, 0, 0);
    return record.mask = canvas;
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
      const inverted = row.color === 'invert' && (row.type !== 'image' || row.image_mask);
      const gray = row.color === 'gray' ? Math.max(0, Math.min(15, row.gray)) * 17 :
        row.color === 'white' || inverted ? 255 : 0;
      context.save();
      context.fillStyle = context.strokeStyle = 'rgb(' + [gray, gray, gray].join(',') + ')';
      if (inverted) context.globalCompositeOperation = 'difference';
      context.lineWidth = row.stroke || 1;
      if (row.type === 'circle') {
        paintPreviewBackground(context, row, row.x - row.radius, row.y - row.radius,
          row.radius * 2 + 1, row.radius * 2 + 1);
      } else if (row.type === 'line') {
        paintPreviewBackground(context, row, Math.min(row.x, row.x2), Math.min(row.y, row.y2),
          Math.abs(row.x2 - row.x) + 1, Math.abs(row.y2 - row.y) + 1);
      } else if (row.width && row.height) {
        paintPreviewBackground(context, row, row.x, row.y, row.width, row.height);
      }
      if (row.type === 'text' || row.type === 'time') {
        drawCoverText(context, row);
      } else if (Object.hasOwn(weatherLabels, row.type)) {
        drawWeatherPreview(context, row);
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
          context.filter = row.image_mask ? 'brightness(' + (gray / 255) + ')' : 'grayscale(1)';
          context.drawImage(row.image_mask ? imagePreviewMask(record) : record.image, row.x, row.y, row.width, row.height);
        } else record?.waiting?.set(canvas, document);
      } else if (row.type === 'rect') {
        if (row.fill) context.fillRect(row.x, row.y, row.width, row.height);
        else context.strokeRect(row.x, row.y, row.width, row.height);
      } else if (row.type === 'line') {
        context.beginPath(); context.moveTo(row.x, row.y); context.lineTo(row.x2, row.y2); context.stroke();
      } else if (row.type === 'circle') {
        const radius = Math.max(0, row.radius);
        context.beginPath();
        context.arc(row.x, row.y, radius, 0, Math.PI * 2);
        const inner = radius - Math.max(1, row.stroke);
        if (!row.fill && inner > 0) {
          context.moveTo(row.x + inner, row.y);
          context.arc(row.x, row.y, inner, 0, Math.PI * 2);
        }
        context.fill('evenodd');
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

  function newLayerDialog(layout, alarm, append, message) {
    const dialog = element('dialog', undefined, 'layer-dialog');
    const heading = element('h2');
    const options = element('div', undefined, 'options');
    const notice = element('p', '', 'feedback');
    heading.id = 'layer-dialog-title';
    notice.setAttribute('role', 'status');
    dialog.setAttribute('aria-labelledby', heading.id);
    const title = element('div', undefined, 'panel-title');
    title.append(heading, button('关闭', () => dialog.close()));
    dialog.append(title, options, notice);

    function show(text, entries, back) {
      heading.textContent = text;
      feedback(notice, '');
      options.replaceChildren(...entries);
      if (back) options.append(button('返回', back));
    }
    const x = Math.round(layout.width / 10), y = Math.round(layout.height / 8);
    const add = row => {
      if (layout.elements.length >= 32) {
        feedback(notice, '最多 32 个图层。', true);
        return;
      }
      dialog.close();
      append(row);
    };
    const addText = () => add({type: 'text', x, y, text: '晨昏线', font_size: 96, font: 'auto'});
    const addTime = () => add({type: 'time', x, y, style: 'digits', font_size: 224, font: 'auto'});
    function shapes() {
      show('形状', [
        button('矩形', () => add({type: 'rect', x, y, width: 480, height: 300, stroke: 1, fill: true})),
        button('线条', () => add({type: 'line', x, y, x2: layout.width - x, y2: y, stroke: 1})),
        button('圆形', () => add({type: 'circle', x, y, radius: 150, stroke: 1, fill: false})),
      ], chooseType);
    }
    function picture() {
      const file = inputField('file', '', async () => {
        if (!file.files[0]) return;
        if (layout.elements.length >= 32) {
          feedback(notice, '最多 32 个图层。', true);
          return;
        }
        file.disabled = true;
        feedback(notice, '正在上传图片…');
        try {
          const image = await uploadImage(file.files[0], layout.width, layout.height);
          if (dialog.open && file.isConnected)
            add({type: 'image', x: 0, y: 0, ...image, floyd_steinberg: true});
        } catch (error) {
          feedback(dialog.open ? notice : message, error.message, true);
        } finally { file.disabled = false; file.value = ''; }
      });
      file.accept = 'image/jpeg,image/png';
      show('图片', [field('选择 JPG 或 PNG', file)], chooseType);
    }
    function weatherOptions() {
      const details = element('div', undefined, 'fields');
      let count, length;
      const type = selectInput(weatherKinds, 'weather_now', update);
      type.setAttribute('aria-label', '天气块');
      function update() {
        const limits = weatherLimits[type.value];
        details.replaceChildren();
        count = undefined;
        length = undefined;
        if (!limits) return;
        count = inputField('number', limits[0], () => {});
        count.min = 2; count.max = limits[1]; count.step = 1; count.required = true;
        length = inputField('number', Math.max(520, Math.round(layout.width * .78)), () => {});
        length.min = 520; length.max = layout.width; length.step = 1; length.required = true;
        details.append(field(limits[2], count), field('总长度（像素）', length));
      }
      show('天气', [field('天气块', type), details, button('添加天气块', () => {
        if (count && !count.reportValidity()) return;
        if (length && !length.reportValidity()) return;
        const overview = type.value === 'weather_now';
        const width = length ? length.valueAsNumber : Math.max(320, Math.round(layout.width * .44));
        const height = Math.max(overview ? 150 : 200, Math.round(layout.height * (overview ? .16 : .21)));
        if (width > layout.width || height > layout.height) {
          feedback(notice, '画面尺寸不足以放入这个天气块。', true);
          return;
        }
        const below = layout.elements.reduce((bottom, row) =>
          Object.hasOwn(weatherLabels, row.type) ? Math.max(bottom, row.y + row.height + 24) : bottom, y);
        const row = {type: type.value, x: Math.min(x, layout.width - width),
          y: Math.min(below, layout.height - height), width, height};
        if (count) row.forecast_count = count.valueAsNumber;
        add(row);
      }, '')], modules);
      update();
    }
    function modules() {
      show('特殊模块', [button('实时钟表', addTime), button('天气', weatherOptions)], chooseType);
    }
    function chooseType() {
      const entries = [button('文字', addText), button('图片', picture), button('形状', shapes)];
      if (alarm) entries.push(button('特殊模块', modules));
      show('新建图层', entries);
    }
    return {dialog, open: () => { chooseType(); dialog.showModal(); }};
  }

  function bindLayerDrag(list, grip, item, index, reorder) {
    let drag;
    const clear = () => {
      if (!drag) return;
      clearTimeout(drag.timer);
      item.classList.remove('dragging');
      drag.target?.classList.remove('drop-target');
      drag = undefined;
    };
    grip.onpointerdown = event => {
      if (event.button !== 0) return;
      clear();
      const start = {pointer: event.pointerId, x: event.clientX, y: event.clientY};
      drag = start;
      grip.setPointerCapture(start.pointer);
      start.timer = setTimeout(() => {
        if (drag !== start) return;
        start.held = true;
        item.classList.add('dragging');
      }, 300);
    };
    grip.onpointermove = event => {
      if (drag?.pointer !== event.pointerId) return;
      if (!drag.held && Math.hypot(event.clientX - drag.x, event.clientY - drag.y) > 10) {
        clear();
        return;
      }
      if (!drag.held) return;
      const bounds = list.getBoundingClientRect();
      if (event.clientY < 64 && bounds.top < 0) window.scrollBy(0, -18);
      if (event.clientY > innerHeight - 64 && bounds.bottom > innerHeight) window.scrollBy(0, 18);
      const y = Math.max(bounds.top + 2, Math.min(bounds.bottom - 2, event.clientY));
      const target = [...list.children].find(row => {
        const box = row.getBoundingClientRect();
        return y <= box.bottom + 4;
      }) || list.lastElementChild;
      drag.target?.classList.remove('drop-target');
      drag.target = target;
      if (target !== item) target.classList.add('drop-target');
    };
    grip.onpointerup = event => {
      if (drag?.pointer !== event.pointerId) return;
      const target = drag.held ? drag.target : null;
      clear();
      if (target && target !== item) reorder(index, Number(target.dataset.layerIndex));
    };
    grip.onpointercancel = grip.onlostpointercapture = clear;
    grip.oncontextmenu = event => event.preventDefault();
    grip.onkeydown = event => {
      if (event.key !== 'ArrowUp' && event.key !== 'ArrowDown') return;
      event.preventDefault();
      reorder(index, index + (event.key === 'ArrowUp' ? 1 : -1), true);
    };
  }

  function coverEditor(page, model, message) {
    const editable = model.view === 'local';
    const document = editable ? model.draft : model.data.cloud.document || blankCover();
    const stage = element('div', undefined, 'stack');
    const preview = element('div', undefined, 'preview');
    const canvas = element('canvas');
    canvas.setAttribute('aria-label', '灰阶构图预览');
    const previewTitle = element('div', undefined, 'row-title');
    previewTitle.append(element('h3', '预览'), element('span', document.width + ' × ' + document.height, 'muted'));
    preview.append(previewTitle, canvas);
    stage.append(preview);
    const panel = element('section', undefined, 'card stack');
    const layers = element('div', undefined, 'layer-list');
    const kinds = {text: '文字', time: '实时钟表', image: '图片', rect: '矩形', line: '线条',
      circle: '圆形', ...weatherLabels};
    const alarmCover = page === 'background';
    const positionInputs = new Map();
    const layerEditors = new Map();
    const mark = () => { model.dirty = true; drawCover(canvas, document); };
    function showLayer(row) {
      model.editedLayer = row;
      for (const [item, {edit, controls}] of layerEditors) {
        controls.hidden = item !== row;
        edit.setAttribute('aria-expanded', item === row);
      }
    }
    function reorder(from, to, focus = false) {
      if (from === to || to < 0 || to >= document.elements.length) return;
      const [row] = document.elements.splice(from, 1);
      document.elements.splice(to, 0, row);
      if (focus) model.focusLayer = row;
      mark();
      showDesign();
    }
    panel.append(checkbox('启用自定义画面', document.enabled, value => {
      document.enabled = value; mark();
    }, !editable));
    if (editable) {
      const newLayer = newLayerDialog(document, alarmCover, row => {
        document.elements.push(row);
        document.enabled = true;
        model.editedLayer = row;
        mark();
        showDesign();
      }, message);
      const creation = element('section', undefined, 'card new-layer-card');
      creation.append(element('h3', '添加图层'), button('新建', newLayer.open, ''), newLayer.dialog);
      stage.append(creation);
    }
    panel.prepend(element('h3', '图层列表'));
    if (editable && document.elements.length > 1)
      panel.append(element('small', '单击编辑，长按右侧手柄调整顺序。最上方的图层最后绘制。'));
    for (const [index, row] of [...document.elements.entries()].reverse()) {
      const weather = Object.hasOwn(weatherLabels, row.type);
      const item = element('section', undefined, 'layer-item');
      item.dataset.layerIndex = index;
      const head = element('div', undefined, 'layer-header');
      const layerName = kinds[row.type] || row.type;
      const edit = button('', () => showLayer(model.editedLayer === row ? null : row), 'secondary layer-title');
      edit.append(element('span', layerName), element('small', '编辑'));
      edit.setAttribute('aria-label', '编辑' + layerName);
      const controls = element('div', undefined, 'layer-edit stack');
      controls.id = 'layer-edit-' + index;
      edit.setAttribute('aria-controls', controls.id);
      layerEditors.set(row, {edit, controls});
      head.append(edit);
      if (editable && document.elements.length > 1) {
        const grip = button('⠿', null, 'secondary layer-grip');
        grip.setAttribute('aria-label', '调整' + layerName + '图层顺序');
        bindLayerDrag(layers, grip, item, index, reorder);
        head.append(grip);
        if (model.focusLayer === row) queueMicrotask(() => {
          model.focusLayer = null;
          if (grip.isConnected) grip.focus({preventScroll: true});
        });
      }
      item.append(head, controls);
      const fields = element('div', undefined, 'fields');
      const change = (key, value) => { row[key] = value; mark(); };
      const num = (key, title, minimum, maximum) => {
        const input = inputField('number', row[key] ?? 0, value => change(key, Number(value)), !editable);
        input.min = minimum; input.max = maximum; input.step = 1;
        fields.append(field(title, input));
        return input;
      };
      const choice = (key, title, options, fallback) => {
        const input = selectInput(options, row[key] ?? fallback, value => change(key, value));
        input.disabled = !editable;
        fields.append(field(title, input));
      };
      const xInput = num('x', '横向位置', weather ? 0 : -16384, weather ? document.width - row.width : 16384);
      const yInput = num('y', '纵向位置', weather ? 0 : -16384, weather ? document.height - row.height : 16384);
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
      if (row.type === 'image')
        fields.append(checkbox('FS 抖动', row.floyd_steinberg === true, value => change('floyd_steinberg', value), !editable));
      if (weather) {
        const limits = weatherLimits[row.type];
        const width = num('width', limits ? '总长度（像素）' : '宽度', limits ? 520 : 320, document.width - row.x);
        const height = num('height', '高度', limits ? 200 : 150, document.height - row.y);
        const updateBounds = () => {
          xInput.max = document.width - row.width;
          yInput.max = document.height - row.height;
          width.max = document.width - row.x;
          height.max = document.height - row.y;
        };
        for (const input of [xInput, yInput, width, height]) input.addEventListener('input', updateBounds);
        positionInputs.set(row, {xInput, yInput, updateBounds});
        if (limits) {
          const input = num('forecast_count', limits[2], 2, limits[1]);
          input.value = row.forecast_count ?? limits[0];
        }
      }
      if (row.type === 'line') { num('x2', '线尾横坐标', -16384, 16384); num('y2', '线尾纵坐标', -16384, 16384); }
      if (row.type === 'circle') {
        const radius = num('radius', '半径', 1, 4096);
        const stroke = num('stroke', '圈厚度（像素）', 1, row.radius);
        stroke.disabled = !editable || row.fill;
        radius.addEventListener('input', () => {
          if (!Number.isInteger(row.radius) || row.radius < 1 || row.radius > 4096) return;
          stroke.max = row.radius;
          if (row.stroke > row.radius) {
            stroke.value = row.radius;
            change('stroke', row.radius);
          }
        });
        fields.append(checkbox('实心填充', row.fill, value => {
          stroke.disabled = value;
          change('fill', value);
        }, !editable));
      }
      if (row.type === 'rect') {
        num('stroke', '边线宽度', 1, 16);
        fields.append(checkbox('实心填充', row.fill, value => change('fill', value), !editable));
      }
      const paints = row.type === 'image' ? [['original', '图像原色'], ...layerPaints] : layerPaints;
      const painting = row.type === 'image' && !row.image_mask ? 'original' :
        row.background === 'black' ? 'black_bg' : row.background === 'white' ? 'white_bg' : row.color || 'black';
      const appearance = selectInput(paints, painting, value => {
        delete row.background;
        delete row.image_mask;
        delete row.color;
        if (row.type === 'image' && value !== 'original') row.image_mask = true;
        if (value === 'black_bg' || value === 'white_bg') {
          row.background = value === 'black_bg' ? 'black' : 'white';
          row.color = value === 'black_bg' ? 'white' : 'black';
        } else if (value !== 'original') row.color = value;
        if (value === 'gray' && row.gray === undefined) row.gray = 8;
        mark();
        showDesign();
      });
      appearance.disabled = !editable;
      appearance.setAttribute('aria-label', '图层外观');
      fields.append(field('图层外观', appearance));
      if (painting === 'gray') num('gray', '灰阶（0 黑，15 白）', 0, 15);
      controls.append(fields);
      if (editable) {
        const actions = element('div', undefined, 'actions');
        actions.append(button('删除图层', () => {
          document.elements.splice(index, 1);
          model.editedLayer = null;
          mark(); showDesign();
        }));
        controls.append(actions);
      }
      layers.append(item);
    }
    showLayer(model.editedLayer);
    if (!document.elements.length) panel.append(element('p', '暂无图层', 'muted'));
    panel.append(layers);
    if (editable) panel.append(saveButton(page, model, message, () => {
      for (const row of document.elements) {
        if (row.type === 'text' && (!row.text.trim() || new TextEncoder().encode(row.text).length > 192))
          throw new Error('每个文字图层须填写 1 至 192 字节。');
        if (row.type === 'circle' && (![row.radius, row.stroke].every(Number.isInteger) ||
            row.radius < 1 || row.radius > 4096 || row.stroke < 1 || row.stroke > row.radius))
          throw new Error('圆形圈厚度须在 1 像素到半径之间。');
        if (Object.hasOwn(weatherLabels, row.type) &&
            (![row.x, row.y, row.width, row.height].every(Number.isInteger) ||
              row.x < 0 || row.y < 0 || row.width < (row.type === 'weather_now' ? 320 : 520) ||
              row.height < (row.type === 'weather_now' ? 150 : 200) ||
              row.x + row.width > document.width || row.y + row.height > document.height))
          throw new Error('请检查「' + weatherLabels[row.type] + '」的尺寸和位置，天气块须完整放在画面内。');
        const limits = weatherLimits[row.type];
        if (limits && row.forecast_count !== undefined &&
            (!Number.isInteger(row.forecast_count) || row.forecast_count < 2 || row.forecast_count > limits[1]))
          throw new Error(limits[2] + '须为 2–' + limits[1] + ' 的整数。');
      }
    }));
    if (editable && positionInputs.size) {
      canvas.style.touchAction = 'none';
      canvas.style.cursor = 'move';
      let drag;
      const position = event => {
        const bounds = canvas.getBoundingClientRect();
        return {x: (event.clientX - bounds.left) * document.width / bounds.width,
          y: (event.clientY - bounds.top) * document.height / bounds.height};
      };
      canvas.onpointerdown = event => {
        if (event.button !== 0 || drag) return;
        const target = position(event);
        const row = [...positionInputs.keys()].find(item =>
          target.x >= item.x && target.x < item.x + item.width &&
          target.y >= item.y && target.y < item.y + item.height);
        if (!row || row.width > document.width || row.height > document.height) return;
        const inputs = positionInputs.get(row);
        showLayer(row);
        drag = {row, inputs, pointer: event.pointerId, dx: target.x - row.x, dy: target.y - row.y};
        canvas.setPointerCapture(event.pointerId);
      };
      canvas.onpointermove = event => {
        if (drag?.pointer !== event.pointerId) return;
        const {row, inputs} = drag;
        const target = position(event);
        row.x = Math.round(Math.max(0, Math.min(document.width - row.width, target.x - drag.dx)));
        row.y = Math.round(Math.max(0, Math.min(document.height - row.height, target.y - drag.dy)));
        inputs.xInput.value = row.x;
        inputs.yInput.value = row.y;
        inputs.updateBounds();
        mark();
      };
      canvas.onlostpointercapture = () => { drag = undefined; };
    }
    drawCover(canvas, document);
    stage.append(panel);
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
      const loadModel = key => {
        const current = cache.get(key);
        return current && !current.refresh ? current : reloadVersion(key);
      };
      const model = await loadModel(page);
      const background = page === 'alarm' ? await loadModel('background') : null;
      const editor = background || model;
      const layout = model.view === 'local' ? editor.draft : editor.data.cloud.document;
      if (page !== 'boot' && !weatherInfo &&
          layout?.elements.some(row => Object.hasOwn(weatherLabels, row.type))) {
        try { weatherInfo = await get('/portal/weather'); }
        catch { /* The layout editor is still usable while status is unavailable. */ }
      }
      if (id !== renderId) return;
      const message = element('p', status, 'feedback');
      message.setAttribute('role', 'status');
      if (cloudJob) cloudJob.message = message;
      const versions = versionPanel(page, model, message);
      if (background) {
        background.view = model.view;
        const layoutMessage = element('p', '', 'feedback design-feedback');
        layoutMessage.setAttribute('role', 'status');
        target.replaceChildren(coverEditor('background', background, layoutMessage), layoutMessage, versions,
          element('h2', '闹钟时间'), alarmEditor(model, message));
      } else {
        target.replaceChildren(coverEditor(page, model, message), versions);
      }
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
