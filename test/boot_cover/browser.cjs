const {chromium}=require('.cache/codex-runtimes/codex-primary-runtime/dependencies/node/node_modules/playwright');
const fs=require('node:fs/promises'), http=require('node:http'), assert=require('node:assert/strict');
const root='cloud-backend/terminator/public';
(async()=>{
 const server=http.createServer(async(req,res)=>{try{const path=new URL(req.url,'http://localhost').pathname;res.setHeader('Content-Type',path.endsWith('.js')?'text/javascript':path.endsWith('.css')?'text/css':path.endsWith('.svg')?'image/svg+xml':'text/html');res.end(await fs.readFile(root+(path==='/'?'/index.html':path)));}catch{res.writeHead(404);res.end();}});
 await new Promise(r=>server.listen(0,'127.0.0.1',r));
 const browser=await chromium.launch({headless:true,channel:"msedge"});
 try {
 for(const width of [1280,390]) {
 const page=await browser.newPage({viewport:{width,height:950},hasTouch:width===390});const errors=[];page.on('pageerror',e=>errors.push(e.message));
 let rejectPublish=true;
 let state={binding_id:'fixture',width:825,height:1280,revision:0,applied_revision:0,compatible:true,custom_name:null,document_json:null};
 const devices=[{device_id:'AABBCCDDEE01',firmware:'ED115OC1,TERMINATORv2.1/2.2',device_name:'ED115OC1,TERMINATORv2.1/2.2'}];
 await page.route('**/api/**',async route=>{
  const p=new URL(route.request().url()).pathname;let data={};
  if(p==='/api/me')data={authenticated:true,user:{id:1}};
  if(p==='/api/devices')data={devices};
  if(p==='/api/books')data={books:[]};
  if(p==='/api/alarm')data={revision:0,minutes:420,enabled:false};
  if(p==='/api/records')data={records:[]};
  if(p==='/api/cover')data=state;
  if(p==='/api/cover/publish' && rejectPublish){rejectPublish=false;await route.fulfill({status:409,json:{message:'测试版本冲突'}});return;}
  if(p==='/api/cover/publish'){const b=route.request().postDataJSON();assert.equal(b.cover.elements.length,5);state={...state,revision:state.revision+1,document_json:JSON.stringify(b.cover)};data=state;}
  if(p==='/api/devices/rename'){devices[0].device_name=route.request().postDataJSON().name;data={ok:true};}
  await route.fulfill({json:data});
 });
 await page.goto('http://127.0.0.1:'+server.address().port);
 await page.locator('#devices-tab').click();await page.locator('#cover-editor').waitFor({state:'visible'});
 for(const type of ['text','line','rect','circle']) await page.locator('[data-add-element="'+type+'"]').click();
 assert.equal(await page.locator('#cover-elements button').count(),4);
 await page.locator('#cover-elements button').first().click();
 const initial=await page.evaluate(()=>({x:coverDraft.elements[0].x,y:coverDraft.elements[0].y}));
 for(const align of ['center','right','left']){await page.locator('[data-align="'+align+'"]').click();assert.equal(await page.evaluate(()=>coverDraft.elements[0].x),initial.x);assert.equal(await page.evaluate(()=>coverDraft.elements[0].align),align);}
 for(const angle of [90,180,270,0]){await page.locator('#text-rotate').click();assert.equal(await page.evaluate(()=>coverDraft.elements[0].rotation),angle);}
 await page.locator('#text-vertical').click();assert.equal(await page.evaluate(()=>coverDraft.elements[0].vertical),true);
 await page.locator('#cover-properties textarea').fill('晨昏\n阅读');await page.locator('#cover-properties textarea').press('Tab');
 assert.equal(await page.locator('#cover-preview g[data-element="0"] text').count(),4);
 await page.locator('#layer-color').selectOption('invert');
 assert.equal(await page.locator('#cover-preview g[data-element="0"]').evaluate(n=>getComputedStyle(n).mixBlendMode),'difference');
 await page.locator('#layer-color').selectOption('gray');await page.locator('#layer-gray').fill('7');
 assert.equal(await page.evaluate(()=>coverDraft.elements[0].gray),7);
 await page.locator('#layer-color').selectOption('white');assert.equal(await page.evaluate(()=>coverDraft.elements[0].color),'white');
 await page.locator('#layer-color').selectOption('invert');
 await page.locator('#element-copy').click();assert.equal(await page.locator('#cover-elements button').count(),5);
 assert.equal(await page.evaluate(()=>coverDraft.elements[1].y-coverDraft.elements[0].y),10);
 assert.equal(await page.locator('#cover-move-all').count(),0);
 const circle=page.locator('#cover-preview circle[data-element]');await circle.scrollIntoViewIfNeeded();
 const box=await circle.boundingBox();const previous=await page.evaluate(()=>({...coverDraft.elements[4]}));
 if(width===390){
 const cdp=await page.context().newCDPSession(page),x=box.x+box.width/2,y=box.y+box.height/2;
 await cdp.send('Input.dispatchTouchEvent',{type:'touchStart',touchPoints:[{x,y}]});
 await cdp.send('Input.dispatchTouchEvent',{type:'touchMove',touchPoints:[{x:x+15,y:y+18}]});
 await cdp.send('Input.dispatchTouchEvent',{type:'touchEnd',touchPoints:[]});
 }else{await page.mouse.move(box.x+box.width/2,box.y+box.height/2);await page.mouse.down();await page.mouse.move(box.x+box.width/2+15,box.y+box.height/2+18,{steps:4});await page.mouse.up();}
 const moved=await page.evaluate(()=>coverDraft.elements[4]);assert.ok(moved.x>previous.x&&moved.y>previous.y);
 await page.locator('#cover-publish').click();await page.waitForFunction(()=>document.getElementById('cover-publish-status').textContent.includes('测试版本冲突'));assert.equal(await page.evaluate(()=>coverDirty),true);
 await page.locator('#cover-publish').click();await page.waitForFunction(()=>document.getElementById('cover-message').textContent.includes('已发布'));
 const oldSequence=await page.evaluate(()=>coverSequence);
 await page.locator('#cover-reload').click();await page.waitForFunction(old=>coverSequence>old && coverState!==null && coverDraft?.elements.length===5 && !coverDirty,oldSequence);
 assert.equal(JSON.parse(state.document_json).elements.length,5);
 // Partial negative coordinates survive; fully outside elements disappear on commit.
 await page.locator('#cover-elements button').nth(3).click();
 const xInput=page.locator('#cover-properties label').filter({hasText:/^X$/}).locator('input');
 await xInput.fill('-10');await xInput.press('Tab');
 assert.equal(await page.evaluate(()=>coverDraft.elements.length),5);
 assert.equal(await page.evaluate(()=>coverDraft.elements[3].x),-10);
 await page.evaluate(()=>{coverDirty=false;});
 await page.locator('#device-name').fill('床头小屏');await page.locator('#name-save').click();await page.waitForFunction(()=>document.getElementById('device-select').selectedOptions[0].textContent==='床头小屏');
 assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth>innerWidth),false);

 await page.evaluate(()=>{
 coverDraft.elements=[{type:'rect',x:50,y:50,width:300,height:300,stroke:1,fill:true,color:'black'},{type:'rect',x:200,y:200,width:300,height:300,stroke:1,fill:true,color:'invert'}];coverSelected=-1;coverDraw();
 });
 await page.locator('#cover-preview').scrollIntoViewIfNeeded();
 const samples=await page.evaluate(()=>[[100,100,0],[250,250,255],[450,450,0],[650,650,255]].map(([x,y,value])=>{const p=new DOMPoint(x,y).matrixTransform(document.getElementById('cover-preview').getScreenCTM());return [Math.round(p.x),Math.round(p.y),value];}));
 await fs.writeFile(__dirname+'/color-samples-'+width+'.json',JSON.stringify(samples));
 await page.screenshot({path:__dirname+'/color-preview-'+width+'.png'});
 await page.screenshot({path:__dirname+'/preview-'+width+'.png',fullPage:true});
 assert.deepEqual(errors,[]);console.log('PASS editor '+width+'px: four primitives, publish, rename, no horizontal overflow/runtime errors');await page.close();
 }
 } finally {await browser.close();server.close();}
})().catch(e=>{console.error(e);process.exit(1)});

