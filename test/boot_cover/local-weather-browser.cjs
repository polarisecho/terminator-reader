const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const {chromium} = require('playwright');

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
  const alarm = {revision: 1, enabled: true, alarms: [{minutes: 420, enabled: true, weekdays: 127, once_day: 0}]};
  let cover = {revision: 0, document: null};
  let weather = {configured: false, status: 'unset'};
  page.on('pageerror', error => errors.push(error.message));
  await page.route('http://192.168.4.1/**', async route => {
    const request = route.request();
    const url = new URL(request.url());
    if (request.method() === 'POST' && url.pathname === '/portal/image')
      return route.fulfill({status: 200, body: 'a'.repeat(64)});
    if (request.method() === 'POST') {
      const body = request.postDataJSON();
      posts.push({path: url.pathname, purpose: url.searchParams.get('purpose'), body});
      if (url.pathname === '/portal/cover') cover = {revision: cover.revision + 1, document: body.document};
      if (url.pathname === '/portal/weather' && Object.hasOwn(body, 'latitude'))
        weather = {...body, configured: true, status: 'ready', temperature_2m: 8.4, pm2_5: 58.8};
      return route.fulfill({status: 204});
    }
    switch (url.pathname) {
      case '/': return route.fulfill({contentType: 'text/html; charset=utf-8', body: expand('local_portal_page.h')});
      case '/portal/state':
        return route.fulfill({json: {width: 1404, height: 1872, connected: true, ssid: 'Test Wi-Fi'}});
      case '/portal/alarm':
        return route.fulfill({json: {useLocal: true, master: true, local: alarm, cloud: {revision: 0, alarms: []}}});
      case '/portal/cover':
        return route.fulfill({json: {useLocal: true, local: url.searchParams.get('purpose') === 'alarm'
          ? cover : {revision: 0, document: null}, cloud: {revision: 0, document: null}}});
      case '/portal/weather': return route.fulfill({json: weather});
      case '/portal/settings': return route.fulfill({json: {}});
      default: return route.fulfill({status: 404});
    }
  });
  await page.goto('http://192.168.4.1/');
  await page.getByRole('tab', {name: '封面与闹钟'}).click();
  const newLayer = page.getByRole('button', {name: '新建', exact: true});
  await newLayer.click();
  assert.equal(await page.getByRole('button', {name: '特殊模块'}).count(), 0);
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
  if (process.env.PORTAL_PREVIEW) {
    await page.getByRole('tab', {name: '封面与闹钟'}).click();
    await page.getByRole('heading', {name: '图层列表'}).waitFor();
    await page.evaluate(() => window.scrollTo(0, 0));
    await page.screenshot({path: process.env.PORTAL_PREVIEW, fullPage: true});
  }
  assert.deepEqual(errors, []);
  await page.close();
}

(async () => {
  const browser = await chromium.launch({headless: true, channel: process.env.PLAYWRIGHT_CHANNEL || 'msedge'});
  try {
    await test(browser);
    console.log('PASS alarm editor: forecast spans and lengths, thick rings, layer order, paint, FS and weather settings');
  } finally { await browser.close(); }
})().catch(error => { console.error(error); process.exitCode = 1; });
