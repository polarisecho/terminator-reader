const {chromium}=require('.cache/codex-runtimes/codex-primary-runtime/dependencies/node/node_modules/playwright');
const fs=require('node:fs/promises'),http=require('node:http'),assert=require('node:assert/strict');
(async()=>{const root='cloud-backend/terminator/public';
 const server=http.createServer(async(req,res)=>{try{const path=new URL(req.url,'http://localhost').pathname;res.setHeader('Content-Type',path.endsWith('.js')?'text/javascript':path.endsWith('.css')?'text/css':path.endsWith('.svg')?'image/svg+xml':'text/html');res.end(await fs.readFile(root+(path==='/'?'/index.html':path)));}catch{res.writeHead(404);res.end();}});await new Promise(r=>server.listen(0,'127.0.0.1',r));
 const browser=await chromium.launch({headless:true,channel:'msedge'});
 try{for(const width of [390,1280]){const page=await browser.newPage({viewport:{width,height:1000}});const errors=[];page.on('pageerror',e=>errors.push(e.message));let config={binding_id:'fixture',revision:0,applied_revision:0,minutes:420,enabled:false};let conflict=true,preferences={home_page:'reading',default_device:'AABBCCDDEE01'};
 let originalReads=0;
 const originalPath='/api/gallery/'+'a'.repeat(64),legacyPath='/api/gallery/'+'b'.repeat(64);
 const png=Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVQIHWP4z8DwHwAFgAI/ScLbtAAAAABJRU5ErkJggg==','base64');
 await page.route('**/api/**',async route=>{let data={};const req=route.request(),p=new URL(req.url()).pathname;
 if(p==='/api/preferences'){if(req.method()==='POST')preferences=req.postDataJSON();data=preferences;}
 if(p==='/api/me')data={authenticated:true,user:{id:1}};
 if(p==='/api/devices')data={devices:[{device_id:'AABBCCDDEE01',firmware:'ED103TC2,TERMINATORv2',device_name:'阅读器'}]};
 if(p==='/api/cover')data={binding_id:'cover',width:1404,height:1872,revision:0,compatible:true};
 if(p===originalPath){
   if(!new URL(req.url()).search)originalReads++;
   return route.fulfill({contentType:'image/png',headers:{'Cache-Control':'no-store'},body:png});
 }
 if(p===legacyPath){
   return new URL(req.url()).search
     ? route.fulfill({contentType:'image/png',body:png})
     : route.fulfill({contentType:'application/octet-stream',body:Buffer.from('RG04 legacy grayscale')});
 }
 if(p==='/api/gallery')data={images:[{asset_id:'a'.repeat(64),name:'样例图片',width:640,height:480}]};
 if(p==='/api/records')data={records:[]};
 if(p==='/api/book-times')data={books:[{book_id:'0123456789abcdef',title:'上传时长示例',reading_seconds:3600}]};
 if(p==='/api/books')data={books:[{book_id:'0123456789abcdef',title:'EPUB 标题示例',source_id:'1234567890abcdef1234567890abcdef',device_id:'AABBCCDDEE01',reading_seconds:1234,bookmark_slots:[1]}]};
 if(p==='/api/alarm'){if(req.method()==='POST'){if(conflict){conflict=false;return route.fulfill({status:409,json:{message:'版本已变化，请刷新后重试'}});}const b=req.postDataJSON();assert.equal(b.minutes,437);assert.equal(b.enabled,true);assert.equal(b.alarms.length,2);assert.equal(b.alarms[1].minutes,750);assert.equal(b.alarms[0].weekdays,31);assert.equal(b.alarms[1].once_date,'2026-12-01');config={...config,...b,revision:1};}data=config;}
 await route.fulfill({json:data});});
 await page.goto('http://127.0.0.1:'+server.address().port);await page.locator('#book-backup-list h3').waitFor();assert.match(await page.locator('#book-backup-list').innerText(),/阅读位置已备份/);assert.doesNotMatch(await page.locator('#book-backup-list').innerText(),/第 \d+ 页/);assert.match(await page.locator('#book-backup-list').innerText(),/书签 1/);
 await page.locator('#books-detail').click();assert.match(await page.locator('#book-shares').innerText(),/上传时长示例/);assert.match(await page.locator('#book-shares').innerText(),/1 小时/);await page.locator('#close-books').click();
 await page.locator('#alarms-tab').click();await page.locator('#alarm-save:not([disabled])').waitFor();await page.locator('#alarm-enabled').check();await page.locator('#alarm-time').fill('07:17');await page.locator('#alarm-add').click();await page.getByLabel('闹钟 2 时间').fill('12:30');await page.getByLabel('闹钟 1 周六',{exact:true}).uncheck();await page.getByLabel('闹钟 1 周日',{exact:true}).uncheck();await page.getByLabel('闹钟 2 重复方式').selectOption('once');await page.getByLabel('闹钟 2 日期').fill('2026-12-01');await page.locator('#alarm-save').click();await page.getByText('版本已变化，请刷新后重试').waitFor();assert.equal(await page.locator('#alarm-time').inputValue(),'07:17');
 await page.locator('#alarm-save').click();await page.getByText('版本 1 · 等待阅读器同步').waitFor();await page.reload();await page.locator('#alarms-tab').click();await page.getByText('版本 1 · 等待阅读器同步').waitFor();assert.equal(await page.locator('#alarm-time').inputValue(),'07:17');
 assert.equal(await page.getByLabel('闹钟 2 时间').inputValue(),'12:30');await page.locator('#devices-tab').click();await page.locator('#pref-home').selectOption('alarms');await page.locator('#pref-save').click();await page.getByText('偏好已保存，下次进入网站生效。').waitFor();await page.reload();await page.locator('#alarm-time').waitFor({state:'visible'});assert.equal(await page.locator('#alarm-time').inputValue(),'07:17');
 await page.locator('#alarm-design').click();await page.locator('#alarm-design-host #cover-editor:not([hidden])').waitFor();
 assert.equal(await page.locator('#design-title').innerText(),'闹钟默认背景');
 await page.locator('#gallery-add-image').click();
 await page.locator('#design-gallery[open]').waitFor();
 await page.getByRole('heading',{name:'样例图片'}).waitFor();
 await page.keyboard.press('Escape');
 await page.locator('#design-gallery').waitFor({state:'hidden'});
 await page.locator('#design-tab').click();await page.locator('#design #cover-editor:not([hidden])').waitFor();
 assert.equal(await page.locator('#design-title').innerText(),'开机封面');
 assert.equal(await page.locator('#cover-add-time').isVisible(),false);
 assert.equal(await page.locator('#cover-publish').isVisible(),true);
 assert.equal(await page.locator('.cover-advanced').evaluate(e=>e.open),false);
 await page.locator('#gallery-add-image').click();
 await Promise.all([
   page.waitForResponse(r=>new URL(r.url()).pathname===originalPath&&!new URL(r.url()).search),
   page.getByRole('button',{name:'加入当前设计'}).click(),
 ]);
 await page.locator('#design-gallery').waitFor({state:'hidden'});
 assert.equal(await page.getByLabel('FS 抖动').isChecked(),true);
 assert.equal(await page.getByLabel('线性灰阶（关闭使用屏幕灰阶方案）').isChecked(),true);
 const image=page.locator('#cover-preview image');
 assert.equal(await image.getAttribute('href'),originalPath);
 await image.scrollIntoViewIfNeeded();
 const node=await image.elementHandle();
 const box=await image.boundingBox();
 const x=box.x+box.width/2,y=box.y+box.height/2;
 const readsBeforeDrag=originalReads;
 await page.mouse.move(x,y);
 await page.mouse.down();
 await page.mouse.move(x+24,y+26,{steps:12});
 assert.equal(await node.evaluate(n=>n.isConnected&&n===document.querySelector('#cover-preview image')),true);
 await page.mouse.up();
 assert.ok(Number(await image.getAttribute('x'))>0);
 assert.ok(Number(await image.getAttribute('y'))>0);
 assert.equal(originalReads,readsBeforeDrag);

 assert.match(await page.locator('#cover-elements [aria-pressed=true]').innerText(),/图片/);
 assert.equal(await page.locator('#element-up').isDisabled(),true);
 assert.equal(await page.locator('#element-down').isDisabled(),true);
 await page.locator('[data-add-element=text]').click();
 assert.equal(await page.locator('#cover-elements button').count(),2);
 assert.equal(await page.locator('#element-up').isEnabled(),true);
 assert.equal(await page.locator('#element-down').isDisabled(),true);
 assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth>innerWidth),false);
 await page.locator('.cover-advanced summary').click();
 const design=JSON.parse(await page.locator('#cover-json').inputValue());
 design.elements[0].asset='b'.repeat(64);
 await page.locator('#cover-json').fill(JSON.stringify(design));
 await Promise.all([
   page.waitForResponse(r=>new URL(r.url()).pathname===legacyPath&&new URL(r.url()).search==='?preview=1'),
   page.locator('#cover-json-apply').click(),
 ]);
 assert.equal(await page.locator('#cover-preview image').getAttribute('href'),legacyPath+'?preview=1');
 await page.locator('#devices-tab').click();assert.equal(await page.locator('#design-editor').isVisible(),false);
 await page.locator('#alarms-tab').click();
 assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth>innerWidth),false);await page.screenshot({path:'test/reader_cloud/alarm-'+width+'.png',fullPage:true});assert.deepEqual(errors,[]);await page.close();console.log('PASS portable web '+width+': editor layout, stable original-image drag and defaults, alarm save and reload');
 }}finally{await browser.close();server.close();}})().catch(e=>{console.error(e);process.exit(1)});
