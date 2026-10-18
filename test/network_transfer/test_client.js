const fs = require('node:fs');
const vm = require('node:vm');
const assert = require('node:assert/strict');
const source = fs.readFileSync(process.argv[2], 'utf8');

function setup(fault, size = 1600000) {
  const bytes = Buffer.alloc(size);
  for (let i = 0; i < size; ++i) bytes[i] = (i * 73 + 19) & 255;
  const server = {id: null, committed: 0, data: Buffer.alloc(size), complete: false,
    writes: 0, posts: 0, gets: 0, saves: 0, injected: false, attempts: [], delays: []};
  const context = {state: {}, current: {}, Map, JSON, Number, Date, Math,
    setTimeout(fn, delay) {server.delays.push(delay); fn();}};
  class XHR {
    constructor() { this.headers = {}; this.upload = {}; }
    open(method, url) {this.method = method; this.url = url;}
    setRequestHeader(key, value) {this.headers[key] = value;}
    reply(status, body) {this.status = status; this.responseText = JSON.stringify(body); this.onload();}
    send(body) {
      if (this.url === '/upload/ack') {this.reply(200, {}); return;}
      if (this.method === 'GET') {
        ++server.gets;
        if (fault === 'offline' || (fault === 'manual' && server.injected)) {this.onerror(); return;}
        if (!server.id) this.reply(404, {code: 'missing'});
        else this.reply(200, {offset: server.committed, complete: server.complete});
        return;
      }
      ++server.posts;
      const offset = Number(this.headers['X-Upload-Offset']);
      server.attempts.push(offset);
      if (fault === 'busy') {this.reply(409, {code: 'busy', message: 'busy'}); return;}
      if (fault === 'offline' || (fault === 'manual' && server.injected)) {this.onerror(); return;}
      if (fault === 'never-arrived' && !server.injected) {server.injected = true; this.onerror(); return;}
      const id = this.headers['X-Upload-Id'];
      if (!server.id) server.id = id;
      assert.equal(id, server.id);
      assert.equal(Number(this.headers['X-Upload-Total']), size);
      assert.ok(offset <= server.committed);
      if ((fault === 'partial' || fault === 'manual') && !server.injected && offset > 0) {
        server.injected = true; body.copy(server.data, offset, 0, Math.min(1436, body.length));
        this.onerror(); return;
      }
      if (offset === server.committed) {
        body.copy(server.data, offset);
        server.committed += body.length;
        ++server.writes;
        if (server.committed === size) {server.complete = true; ++server.saves;}
      }
      if (!server.injected && (fault === 'lost-first' || (fault === 'lost-final' && server.complete))) {
        server.injected = true; this.ontimeout(); return;
      }
      this.reply(200, {offset: server.committed, complete: server.complete, message: 'done'});
    }
  }
  context.XMLHttpRequest = XHR;
  vm.createContext(context); vm.runInContext(source, context);
  const file = {name: '测试.epub', size, lastModified: 123, slice: (a,b) => bytes.subarray(a,b)};
  return {server, bytes, context, recover: () => {fault = 'none';}, run: () => context.sendOne('/upload/book', file, 0, 1, {style: {}}, {style: {}}, '')};
}

(async () => {
  for (const fault of ['none', 'partial', 'lost-first', 'lost-final', 'never-arrived']) {
    const test = setup(fault);
    const result = await test.run();
    assert.equal(result.ok, true, fault + ': ' + result.msg);
    assert.equal(test.server.saves, 1, fault);
    assert.equal(test.server.data.compare(test.bytes), 0, fault);
    assert.ok(test.server.delays.length <= 3);
    if (fault === 'partial') assert.deepEqual(test.server.attempts, [0,735232,735232,1470464]);
    if (fault === 'lost-final') assert.equal(test.server.posts, 3);
  }
  const busy = setup('busy'); assert.equal((await busy.run()).ok, false); assert.equal(busy.server.posts, 1);
  assert.equal(busy.server.gets, 0); assert.equal(busy.server.delays.length, 0);
  const offline = setup('offline'); assert.equal((await offline.run()).ok, false); assert.equal(offline.server.delays.length, 3);
  const tiny = setup('lost-final', 1);assert.equal((await tiny.run()).ok, true);assert.equal(tiny.server.posts,1);
  const manual = setup('manual');assert.equal((await manual.run()).ok,false);
  const originalId=manual.server.id; manual.recover(); assert.equal((await manual.run()).ok,true);
  assert.equal(manual.server.id,originalId);assert.equal(manual.server.saves,1);assert.equal(manual.server.data.compare(manual.bytes),0);
  const empty = setup('none', 0); assert.equal((await empty.run()).ok,false);assert.equal(empty.server.posts,0);
  for (const bad of [{offset:-1,complete:false},{offset:1.5,complete:false},{offset:101,complete:false},{offset:100,complete:false},{offset:0,complete:true}])
    assert.throws(() => tiny.context.checkedUploadOffset(bad,100));
  console.log('PASS: browser resumes partial chunks, recovers lost ACKs, avoids duplicate final saves, bounds retries and preserves busy sessions');
})().catch(error => {console.error(error);process.exit(1);});
