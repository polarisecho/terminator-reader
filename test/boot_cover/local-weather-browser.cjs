const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const {chromium} = require('../browser_config.cjs').playwright();

const src = path.resolve(__dirname, '../../src');
function expand(name) {
  return Array.from(fs.readFileSync(path.join(src, name), 'utf8')
    .matchAll(/R"([A-Za-z]*)\(([\s\S]*?)\)\1"|#include "([^"]+)"/g),
    match => match[3] ? expand(match[3]) : match[2]).join('');
}

async function test(browser) {
  const page = await browser.newPage({viewport: {width: 390, height: 840}, hasTouch: true});
  page.setDefaultTimeout(8000);
  await page.addInitScript(() => {
    const fill = CanvasRenderingContext2D.prototype.fillText;
    window.previewText = new Set();
    CanvasRenderingContext2D.prototype.fillText = function (text, ...args) {
      window.previewText.add(text);
      return fill.call(this, text, ...args);
    };
  });
  const errors = [];
  const posts = [];
  let alarm = {revision: 1, enabled: true, alarms: [{minutes: 420, enabled: true, weekdays: 127, once_day: 0}]};
  const named = new Map();
  let cover = {revision: 0, document: null};
  let boot = {revision: 0, document: null};
  let standby = {revision: 0, document: null};
  let settings = {keepBootCover: true, skipBootCover: true};
  let weather = {configured: false, status: 'unset'};
  let cloudEnabled = false;
  const cloudEditorUrl = 'https://editor.example.invalid/';
  page.on('pageerror', error => errors.push(error.message));
  await page.route('http://192.168.4.1/**', async route => {
    const request = route.request();
    const url = new URL(request.url());
    if (request.method() === 'POST' && url.pathname === '/portal/image')
      return route.fulfill({status: 200, body: 'a'.repeat(64)});
    if (request.method() === 'POST') {
      const body = request.postDataJSON();
      posts.push({path: url.pathname, purpose: url.searchParams.get('purpose'), body});
      if (url.pathname === '/portal/alarm') alarm = {...body, revision: alarm.revision + 1};
      if (url.pathname === '/portal/cover') {
        const id = Number(url.searchParams.get('cover_id'));
        if (id) named.set(id, {revision: (named.get(id)?.revision || 0) + 1, document: body.document});
        else if (url.searchParams.get('purpose') === 'alarm')
          cover = {revision: cover.revision + 1, document: body.document};
        else if (url.searchParams.get('purpose') === 'standby')
          standby = {revision: standby.revision + 1, document: body.document};
        else boot = {revision: boot.revision + 1, document: body.document};
      }
      if (url.pathname === '/portal/settings') settings = {...settings, [body.setting]: !!body.value};
      if (url.pathname === '/portal/weather' && Object.hasOwn(body, 'latitude'))
        weather = {...body, configured: true, status: 'ready', temperature_2m: 8.4, pm2_5: 58.8};
      return route.fulfill({status: 204});
    }
    switch (url.pathname) {
      case '/': return route.fulfill({contentType: 'text/html; charset=utf-8', body: expand('local_portal_page.h')});
      case '/portal/state':
        return route.fulfill({json: {width: 1404, height: 1872, connected: true, ssid: 'Test Wi-Fi',
          cloudEnabled, cloudEditorUrl: cloudEnabled ? cloudEditorUrl : ''}});
      case '/portal/alarm':
        return route.fulfill({json: {useLocal: true, master: true, local: {...alarm,
          covers: [...named].map(([id, version]) => ({id, name: version.document.name}))},
          cloud: {revision: 0, alarms: []}}});
      case '/portal/cover':
        if (url.searchParams.get('purpose') === 'standby')
          return route.fulfill({json: {useBoot: settings.keepBootCover, local: standby}});
        return route.fulfill({json: {useLocal: true, local: Number(url.searchParams.get('cover_id'))
          ? named.get(Number(url.searchParams.get('cover_id'))) || {revision: 0, document: null}
          : url.searchParams.get('purpose') === 'alarm' ? cover : boot, cloud: {revision: 0, document: null}}});
      case '/portal/weather': return route.fulfill({json: weather});
      case '/portal/settings': return route.fulfill({json: settings});
      default: return route.fulfill({status: 404});
    }
  });
  await page.goto('http://192.168.4.1/');
  await page.getByRole('tab', {name: '封面与闹钟'}).click();
  const newLayer = page.getByRole('button', {name: '新建', exact: true});
  await newLayer.waitFor();
  assert.equal(await page.getByRole('button', {name: '同步云端版'}).count(), 0);
  assert.equal(await page.getByRole('link', {name: '打开云端编辑器'}).count(), 0);
  await newLayer.click();
  await page.getByRole('button', {name: '特殊模块'}).waitFor();
  await page.getByRole('button', {name: '关闭'}).click();
  await page.getByRole('button', {name: '闹钟', exact: true}).click();
  await page.getByRole('heading', {name: '闹钟时间'}).waitFor();
  assert(await page.evaluate(() => {
    const preview = document.querySelector('.preview');
    return preview.nextElementSibling.matches('.new-layer-card') &&
      preview.nextElementSibling.nextElementSibling.querySelector('.layer-list');
  }));
  async function openModules() {
    await newLayer.click();
    await page.getByRole('button', {name: '特殊模块', exact: true}).click();
  }
  for (const type of ['weather_now', 'weather_hourly', 'weather_daily']) {
    await openModules();
    await page.getByRole('button', {name: '天气', exact: true}).click();
    await page.getByLabel('天气块', {exact: true}).selectOption(type);
    if (type === 'weather_hourly') {
      await page.getByLabel('小时数').fill('12');
      await page.getByRole('dialog').getByLabel('总长度（像素）').fill('1000');
    }
    if (type === 'weather_daily') {
      await page.getByLabel('天数').fill('7');
      await page.getByRole('dialog').getByLabel('总长度（像素）').fill('920');
    }
    await page.getByRole('button', {name: '添加天气块'}).click();
    const label = {weather_now: '当前天气', weather_hourly: '小时趋势', weather_daily: '逐日趋势'}[type];
    await page.getByRole('button', {name: '编辑' + label, exact: true}).waitFor();
  }
  await page.locator('.layer-edit:not([hidden])').getByLabel('总长度（像素）').fill('880');
  assert(await page.evaluate(() => window.previewText.has('暂无定位')));
  await openModules();
  await page.getByRole('button', {name: '实时钟表', exact: true}).click();
  const clock = page.getByRole('button', {name: '编辑实时钟表'});
  await clock.waitFor();

  const canvas = page.getByLabel('灰阶构图预览');
  await canvas.scrollIntoViewIfNeeded();
  const bounds = await canvas.boundingBox();
  const point = {x: bounds.x + bounds.width * .2, y: bounds.y + bounds.height * .16};
  await page.mouse.move(point.x, point.y);
  await page.mouse.down();
  await page.mouse.move(point.x + 20, point.y + 10, {steps: 4});
  await page.mouse.up();

  const weatherLayer = page.getByRole('button', {name: '编辑当前天气'});
  await weatherLayer.click(); // Collapse the fields opened by the canvas drag.
  await weatherLayer.click();
  await page.locator('.layer-edit:not([hidden])').getByLabel('图层外观', {exact: true}).selectOption('black_bg');
  await weatherLayer.click();
  const grip = page.getByRole('button', {name: '调整当前天气图层顺序'});
  await grip.scrollIntoViewIfNeeded();
  const from = await grip.boundingBox();
  const to = await clock.boundingBox();
  const touch = await page.context().newCDPSession(page);
  const start = {x: from.x + from.width / 2, y: from.y + from.height / 2};
  const end = {x: to.x + to.width / 2, y: to.y + to.height / 2};
  await touch.send('Input.dispatchTouchEvent', {type: 'touchStart', touchPoints: [start]});
  await page.locator('.layer-item.dragging').waitFor();
  for (let i = 1; i <= 8; i++) {
    await touch.send('Input.dispatchTouchEvent', {type: 'touchMove', touchPoints: [
      {x: start.x + (end.x - start.x) * i / 8, y: start.y + (end.y - start.y) * i / 8},
    ]});
  }
  await touch.send('Input.dispatchTouchEvent', {type: 'touchEnd', touchPoints: []});
  assert.equal(await page.locator('.layer-item').first().locator('.layer-title span').textContent(), '当前天气');

  await page.getByRole('button', {name: '保存闹钟画面'}).click();
  await page.getByText('本机闹钟画面已保存。').waitFor();
  assert.deepEqual(cover.document.elements.map(row => row.type),
    ['weather_hourly', 'weather_daily', 'time', 'weather_now']);
  assert(cover.document.elements[3].x > Math.round(1404 / 10));
  assert.equal(cover.document.elements[3].background, 'black');
  assert.equal(cover.document.elements[3].color, 'white');
  assert.equal(cover.document.elements[0].forecast_count, 12);
  assert.equal(cover.document.elements[1].forecast_count, 7);
  assert.equal(cover.document.elements[0].width, 1000);
  assert.equal(cover.document.elements[1].width, 880);
  assert.equal(posts[0].purpose, 'alarm');
  assert.equal(posts[0].path, '/portal/cover');
  assert.deepEqual(await page.getByLabel('时间（北京时间）').inputValue(), '07:00');

  await newLayer.click();
  await page.getByRole('button', {name: '图片', exact: true}).click();
  const imageData = await page.evaluate(() => {
    const canvas = document.createElement('canvas');
    canvas.width = 24; canvas.height = 16;
    canvas.getContext('2d').fillRect(0, 0, 12, 16);
    return canvas.toDataURL().split(',')[1];
  });
  await page.getByLabel('选择 JPG 或 PNG').setInputFiles({
    name: 'test.png', mimeType: 'image/png', buffer: Buffer.from(imageData, 'base64'),
  });
  const image = page.getByRole('button', {name: '编辑图片', exact: true});
  await image.waitFor();
  assert(await page.getByRole('checkbox', {name: 'FS 抖动'}).isChecked());
  await image.click();
  await image.click();
  await page.getByRole('checkbox', {name: 'FS 抖动'}).uncheck();
  const thinLines = page.getByRole('checkbox', {name: '细线增强', exact: true});
  assert.equal(await thinLines.isChecked(), false);
  await thinLines.check();
  await newLayer.click();
  await page.getByRole('dialog').getByRole('button', {name: '形状', exact: true}).click();
  await page.getByRole('dialog').getByRole('button', {name: '圆形', exact: true}).click();
  const thickness = page.getByLabel('圈厚度（像素）');
  await thickness.fill('42');
  const solid = page.getByRole('checkbox', {name: '实心填充'});
  await solid.check();
  assert(await thickness.isDisabled());
  await solid.uncheck();
  assert.equal(await thickness.inputValue(), '42');
  await page.getByRole('button', {name: '保存闹钟画面'}).click();
  await page.getByText('本机闹钟画面已保存。').waitFor();
  assert.equal(cover.document.elements.find(row => row.type === 'image').floyd_steinberg, false);
  assert.equal(cover.document.elements.find(row => row.type === 'image').thin_line_enhancement, true);
  assert.equal(cover.document.elements.at(-1).stroke, 42);
  assert.equal(cover.document.elements.at(-1).fill, false);
  assert.equal(await page.getByText('天气地点', {exact: true}).count(), 0);
  await page.getByRole('tab', {name: '设备设置'}).click();
  await page.getByText('天气地点', {exact: true}).click();
  assert(await page.getByRole('button', {name: '使用手机定位'}).isDisabled());
  await page.getByLabel('纬度').fill('31.23');
  await page.getByLabel('经度').fill('121.47');
  await page.getByRole('button', {name: '保存地点'}).click();
  await page.getByText('天气数据已更新 · 8.4°C · PM2.5 58.8 µg/m³').waitFor();
  assert.deepEqual(posts.at(-1).body, {latitude: 31.23, longitude: 121.47, refresh: true});
  assert.equal(posts.at(-1).path, '/portal/weather');
  await page.getByRole('tab', {name: '封面与闹钟'}).click();
  await page.locator('[data-design="boot"]').click();
  await openModules();
  const dialog = page.getByRole('dialog');
  await dialog.getByRole('button', {name: 'Logo', exact: true}).click();
  assert.equal(await dialog.getByLabel('Logo 类型').inputValue(), 'fantasy');
  await dialog.getByRole('button', {name: '添加 Logo', exact: true}).click();
  const logo = page.getByRole('button', {name: '编辑空想', exact: true});
  await logo.waitFor();
  const logoFields = page.locator('.layer-edit:not([hidden])');
  const logoScale = logoFields.getByLabel('整体缩放（%）');
  const logoStroke = logoFields.getByLabel('统一线宽（100% 时的像素）');
  assert.equal(await logoScale.inputValue(), '100');
  assert.equal(await logoStroke.inputValue(), '1');
  await logoFields.getByLabel('中心 X').fill('620');
  await logoFields.getByLabel('中心 Y').fill('635');
  await logoStroke.fill('8');
  const sample = ([x, y]) => canvas.evaluate((el, [x, y]) => {
    const scale = el.width / 1404;
    return el.getContext('2d').getImageData(Math.floor(x * scale), Math.floor(y * scale), 1, 1).data[0];
  }, [x, y]);
  assert.equal(await sample([1021, 706]), 255, 'ring centers remain transparent');
  const marks = [
    ['右侧圆', [1051, 706]], ['左下圆', [388, 947]], ['左上圆', [511, 253]], ['中央十字', [630, 635]],
  ];
  for (const [name, point] of marks) {
    const toggle = logoFields.getByRole('checkbox', {name, exact: true});
    assert((await sample(point)) < 80, name + ' is visible');
    await toggle.check();
    assert.equal(await sample(point), 255, name + ' is hidden');
    await toggle.uncheck();
  }
  await logoScale.fill('150');
  assert((await sample([1267, 741])) < 80, 'zoom scales the circle, orbit and stroke');
  assert.equal(await sample([1051, 706]), 255, 'zoom leaves the previous circle position clear');
  await logoFields.getByRole('checkbox', {name: '右侧圆', exact: true}).check();
  await logoFields.getByRole('checkbox', {name: '中央十字', exact: true}).check();
  await newLayer.click();
  await page.getByRole('button', {name: '图片', exact: true}).click();
  await page.getByLabel('选择 JPG 或 PNG').setInputFiles({
    name: 'test.png', mimeType: 'image/png', buffer: Buffer.from(imageData, 'base64'),
  });
  assert.equal(await thinLines.isChecked(), false);
  await thinLines.check();
  async function addWeatherAndClock() {
    await openModules();
    await page.getByRole('button', {name: '天气', exact: true}).click();
    await page.getByRole('button', {name: '添加天气块'}).click();
    await openModules();
    await page.getByRole('button', {name: '实时钟表', exact: true}).click();
  }
  await addWeatherAndClock();
  await page.getByRole('button', {name: '保存本机版', exact: true}).click();
  await page.getByText('本机版已保存。', {exact: true}).waitFor();
  assert.equal(boot.document.elements.find(row => row.type === 'image').thin_line_enhancement, true);
  assert.deepEqual(boot.document.elements.map(row => row.type), ['logo', 'image', 'weather_now', 'time']);
  assert.deepEqual(boot.document.elements[0],
    {type: 'logo', variant: 'fantasy', x: 620, y: 635, scale: 150, stroke: 8, hidden: 9});
  await logo.click();
  assert(await logoFields.getByRole('checkbox', {name: '右侧圆', exact: true}).isChecked());
  assert(await logoFields.getByRole('checkbox', {name: '中央十字', exact: true}).isChecked());

  await page.locator('[data-design="standby"]').click();
  const standbySource = page.getByLabel('休眠时显示');
  assert.equal(await standbySource.inputValue(), '1');
  await addWeatherAndClock();
  await page.getByRole('button', {name: '保存待机页面'}).click();
  await page.getByText('待机页面已保存。', {exact: true}).waitFor();
  assert.equal(posts.at(-1).purpose, 'standby');
  assert.deepEqual(standby.document.elements.map(row => row.type), ['weather_now', 'time']);
  assert.equal(boot.document.elements.length, 4);
  for (const name of ['待办', '推荐', '打卡', '节点流']) {
    await openModules();
    await dialog.getByRole('button', {name: 'VP', exact: true}).click();
    await dialog.getByRole('button', {name, exact: true}).click();
    await page.getByRole('button', {name: '编辑' + name, exact: true}).waitFor();
  }
  const vp = page.locator('.layer-edit:not([hidden])');
  await vp.getByLabel('字号（像素）', {exact:true}).fill('36');
  await vp.getByLabel('显示条数', {exact:true}).fill('4');
  assert(await page.evaluate(() => window.previewText.has('示例节点流 4') && window.previewText.has('75%')));
  await page.getByRole('button', {name: '保存待机页面'}).click();
  await page.getByText('待机页面已保存。', {exact: true}).waitFor();
  const vpLayers = standby.document.elements.filter(row => row.type === 'vp');
  assert.deepEqual(vpLayers.map(row => row.module), ['todo', 'recommend', 'daily', 'flow']);
  assert.deepEqual(vpLayers.map(row => row.row_count), [3, 3, 3, 4]);
  assert.deepEqual(vpLayers.slice(0, 3).map(row => row.font_size), [60, 60, 60]);
  assert.equal(vpLayers.at(-1).font_size, 36);
  assert(vpLayers.every((row,index) => index === 0 || row.y > vpLayers[index - 1].y));
  await standbySource.selectOption('0');
  await page.getByText('待机画面设置已保存。', {exact: true}).waitFor();
  assert.equal(settings.keepBootCover, false);
  await page.locator('[data-design="alarm"]').click();
  for (const name of ['晨读', '夜读']) {
    await page.getByRole('button', {name: '新建封面'}).click();
    await page.getByLabel('封面名称').fill(name);
    await page.getByRole('button', {name: '保存闹钟画面'}).click();
    await page.getByText('本机闹钟画面已保存。', {exact: true}).waitFor().catch(async error => {
      throw new Error((await page.locator('.feedback:not(:empty),#design-content>.error').allTextContents()).join(' | '), {cause: error});
    });
  }
  await page.getByRole('button', {name: '添加闹钟'}).click();
  await page.getByLabel('闹钟 1 封面', {exact: true}).selectOption('1');
  await page.getByLabel('闹钟 2 封面', {exact: true}).selectOption('2');
  await page.getByRole('button', {name: '保存本机版', exact: true}).click();
  await page.getByText('本机版已保存。', {exact: true}).waitFor();
  assert.deepEqual(alarm.alarms.map(row => row.cover_id), [1, 2]);
  assert.deepEqual([...named.values()].map(version => version.document.name), ['晨读', '夜读']);
  assert(!posts.some(post => post.path === '/portal/cloud'));
  await page.getByRole('tab', {name: '设备设置'}).click();
  const skipBoot = page.getByRole('checkbox', {name: '跳过开机页面'});
  assert(await skipBoot.isChecked());
  await skipBoot.uncheck();
  await page.getByText('已保存「跳过开机页面」。', {exact: true}).waitFor();
  assert.equal(settings.skipBootCover, false);
  if (process.env.PORTAL_PREVIEW) {
    await page.getByRole('tab', {name: '封面与闹钟'}).click();
    await page.getByRole('heading', {name: '图层列表'}).waitFor();
    await page.evaluate(() => window.scrollTo(0, 0));
    await page.screenshot({path: process.env.PORTAL_PREVIEW, fullPage: true});
  }
  cloudEnabled = true;
  await page.reload();
  await page.getByRole('tab', {name: '封面与闹钟'}).click();
  const cloudEditor = page.getByRole('link', {name: '打开云端编辑器'});
  await cloudEditor.waitFor();
  assert.equal(await cloudEditor.getAttribute('href'), cloudEditorUrl);
  assert(await page.getByRole('button', {name: '同步云端版'}).isVisible());
  assert.deepEqual(errors, []);
  await page.close();
}

(async () => {
  const browser = await chromium.launch({headless: true, channel: process.env.PLAYWRIGHT_CHANNEL || 'msedge'});
  try {
    await test(browser);
    console.log('PASS local editors and optional cloud controls');
  } finally { await browser.close(); }
})().catch(error => { console.error(error); process.exitCode = 1; });
