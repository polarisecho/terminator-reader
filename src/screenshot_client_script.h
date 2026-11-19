R"JS(
(()=>{
  const section=document.getElementById('screenshot-section');
  const lists=new WeakMap();
  let pending=Promise.resolve();
  function load(container,book,reset=false){
    let list=lists.get(container);
    if(list&&list.busy)return;
    if(!list||reset){
      container.replaceChildren();
      list={cursor:'',busy:false,seen:new Set(),count:0,lastDate:null};
      lists.set(container,list);
    }
    list.busy=true;
    if(list.control)list.control.remove();
    const status=document.createElement('span');
    status.className='empty';status.textContent='正在读取……';container.appendChild(status);
    const read=async()=>{
      let again=false;
      try{
        const query=new URLSearchParams();
        if(book!==null)query.set('book',book);
        if(list.cursor)query.set('cursor',list.cursor);
        const response=await fetch('/screenshots?'+query,{cache:'no-store'});
        if(!response.ok)throw Error(response.status===410?'列表已过期':'截图列表读取失败');
        const template=document.createElement('template');template.innerHTML=await response.text();
        const marker=template.content.querySelector('.shot-page');
        if(!marker||marker.dataset.failed!=='0')throw Error('截图目录读取未完成');
        list.cursor=marker.dataset.next;marker.remove();
        for(const node of Array.from(template.content.children)){
          const key=book===null?node.dataset.book:node.getAttribute('href');
          if(list.seen.has(key))continue;
          const date=node.dataset.date||'unknown';
          if(book!==null&&date!==list.lastDate){
            const heading=document.createElement('div');heading.className='shot-date';
            list.lastDate=date;
            heading.textContent=list.lastDate==='unknown'?'日期未知':'-'+list.lastDate+'-';
            container.appendChild(heading);
          }
          list.seen.add(key);++list.count;container.appendChild(node);
        }
        status.remove();
        if(list.cursor!=='0'){
          again=section.open&&(book===null||container.parentElement.open);
          if(!again)control('继续加载',false);
        }
        else if(!list.count){status.textContent='暂无截图';container.appendChild(status);}
      }catch(error){
        status.textContent=error.message+'，可重新读取';
        control('重新读取',true);
      }finally{list.busy=false;if(again)load(container,book);}
    };
    function control(label,reset){
      const button=document.createElement('button');button.type='button';button.textContent=label;
      button.addEventListener('click',()=>load(container,book,reset));
      list.control=button;container.appendChild(button);
    }
    pending=pending.catch(()=>{}).then(read);
  }
  section.addEventListener('toggle',()=>{
    const container=document.getElementById('shots');
    const list=lists.get(container);
    if(section.open&&(!list||(!list.busy&&list.cursor&&list.cursor!=='0')))load(container,null);
  });
  section.addEventListener('toggle',event=>{
    const book=event.target;
    if(!book.classList.contains('book')||!book.open)return;
    const container=book.querySelector('.shot-list');
    const list=lists.get(container);
    if(!list||(!list.busy&&list.cursor&&list.cursor!=='0'))load(container,book.dataset.book);
  },true);
})();
)JS"
