const fs=require('node:fs');
const vm=require('node:vm');
const assert=require('node:assert/strict');
const source=fs.readFileSync(process.argv[2],'utf8');

class Element{
  constructor(tag){this.tag=tag;this.children=[];this.dataset={};this.events=[];this.className='';this.textContent='';this.open=false;}
  get classList(){return {contains:name=>this.className.split(' ').includes(name)};}
  addEventListener(type,callback,capture=false){this.events.push({type,callback,capture});}
  appendChild(node){node.remove();this.children.push(node);node.parentElement=this;return node;}
  remove(){if(this.parentElement){const parent=this.parentElement;parent.children=parent.children.filter(n=>n!==this);this.parentElement=null;}}
  replaceChildren(){for(const node of [...this.children])node.remove();}
  querySelector(selector){return this.children.find(n=>n.classList.contains(selector.slice(1)))||null;}
  getAttribute(name){return this[name]||null;}
  click(){for(const event of this.events)if(event.type==='click')event.callback({target:this});}
}
function node(spec){
  const element=new Element(spec.kind==='shot'?'a':spec.kind==='book'?'details':'span');
  element.className=spec.kind==='marker'?'shot-page':spec.kind;
  if(spec.kind==='marker')element.dataset={next:spec.next,failed:'0',scanning:spec.scanning?'1':'0'};
  if(spec.kind==='shot'){element.dataset.date=spec.date;element.href=spec.href;}
  if(spec.kind==='book'){element.dataset.book=spec.name;const list=new Element('div');list.className='shot-list';element.appendChild(list);}
  return element;
}
const section=new Element('details'),shots=new Element('div');section.appendChild(shots);
const calls=[];
const marker=next=>({kind:'marker',next});
const shot=(href,date)=>({kind:'shot',href,date});
const document={
  getElementById:id=>id==='shots'?shots:section,
  createElement(tag){
    if(tag!=='template')return new Element(tag);
    const template={content:new Element('fragment')};
    Object.defineProperty(template,'innerHTML',{set:text=>JSON.parse(text).forEach(spec=>template.content.appendChild(node(spec)))});
    return template;
  }
};
let delayedResolve=null;
const context={document,URLSearchParams,WeakMap,Set,Promise,Error,Array,
  async fetch(url){
    calls.push(url);
    const q=new URL(url,'http://reader').searchParams,book=q.get('book'),cursor=q.get('cursor');
    let data;
    if(book===null)data=cursor?[{kind:'book',name:'A'},{kind:'book',name:'B'},{kind:'book',name:'C'},marker('0')]:[{...marker('root'),scanning:true}];
    else if(book==='A')data=cursor?[shot('p4.png','20261020'),shot('p3.png','20261019'),shot('unknown1.png','unknown'),shot('unknown2.png','unknown'),marker('0')]:[shot('p5.png','20261020'),marker('a')];
    else if(book==='B'){
      if(cursor)return {ok:false,status:410};
      data=[shot('b.png','20261020'),marker('b')];
    }else if(book==='C'){
      if(!cursor)await new Promise(resolve=>{delayedResolve=resolve;});
      data=[shot(cursor?'c2.png':'c1.png','20261020'),marker(cursor?'0':'c')];
    }
    return {ok:true,text:async()=>JSON.stringify(data)};
  }
};
function toggle(target,open){
  target.open=open;
  for(const event of section.events)
    if(event.type==='toggle'&&(event.capture||target===section))event.callback({target});
}
async function settle(){for(let i=0;i<16;++i)await new Promise(setImmediate);}
function headings(list){return list.children.filter(n=>n.className==='shot-date').map(n=>n.textContent);}

(async()=>{
  vm.createContext(context);vm.runInContext(source,context);
  assert.equal(calls.length,0,'closed screenshot area must not fetch');
  toggle(section,true);await settle();assert.equal(calls.length,2,'root scan continues automatically');
  assert.equal(shots.children.filter(n=>n.className==='book').length,3);
  const [a,b,c]=shots.children.filter(n=>n.className==='book');
  toggle(a,true);await settle();
  const aList=a.querySelector('.shot-list');
  assert.deepEqual(headings(aList),['-20261020-','-20261019-','日期未知']);
  assert.equal(aList.children.filter(n=>n.className==='shot').length,5);
  assert.equal(calls.length,4,'book pages load automatically');
  toggle(a,false);toggle(a,true);await settle();assert.equal(calls.length,4,'reopen uses loaded content');
  toggle(b,true);await settle();
  const bList=b.querySelector('.shot-list');
  assert.ok(bList.children.some(n=>n.textContent==='列表已过期，可重新读取'));
  bList.children.find(n=>n.textContent==='重新读取').click();await settle();
  assert.deepEqual(headings(bList),['-20261020-'],'reload clears old date headers');
  assert.equal(bList.children.filter(n=>n.className==='shot').length,1);
  toggle(c,true);await settle();assert.ok(delayedResolve);
  toggle(c,false);delayedResolve();await settle();
  const cList=c.querySelector('.shot-list');
  assert.equal(cList.children.filter(n=>n.className==='shot').length,1,'closing book pauses automatic paging');
  toggle(c,true);await settle();
  assert.equal(cList.children.filter(n=>n.className==='shot').length,2);
  assert.deepEqual(headings(cList),['-20261020-'],'resumed page does not repeat the day');
  console.log('PASS: lazy default, automatic paging, one date heading across batches, reload, unknown dates and collapse/resume');
})().catch(error=>{console.error(error);process.exit(1);});
