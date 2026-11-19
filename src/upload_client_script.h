// JavaScript literal included inside send_transfer_page.
R"JS(
const uploadJobs = new Map();
function uploadRequest(method, url, blob, headers) {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    xhr.open(method, url);
    xhr.timeout = method === 'GET' ? 10000 : 30000;
    Object.entries(headers || {}).forEach(([key, value]) => xhr.setRequestHeader(key, value));
    xhr.onload = () => {
      let body;
      try { body = JSON.parse(xhr.responseText); }
      catch (_) { reject(new Error('设备返回了无效的上传响应')); return; }
      if (xhr.status >= 200 && xhr.status < 300) resolve(body);
      else {
        const error = new Error(body.message || (body.code === 'missing' ? '上传已过期，请重新选择文件' : '设备拒绝上传'));
        error.status = xhr.status;
        error.code = body.code;
        reject(error);
      }
    };
    xhr.onerror = () => reject(new Error('网络连接中断'));
    xhr.ontimeout = () => reject(new Error('等待设备响应超时'));
    xhr.send(blob || null);
  });
}
function uploadStatus(id) {
  return uploadRequest('GET', '/upload/status?id=' + encodeURIComponent(id), null);
}
function checkedUploadOffset(reply, total) {
  if (!Number.isSafeInteger(reply.offset) || reply.offset < 0 || reply.offset > total ||
      typeof reply.complete !== 'boolean' || reply.complete !== (reply.offset === total))
    throw new Error('设备返回的上传位置不合法');
  return reply.offset;
}
async function sendOne(url, file, index, count, fill, seg, folder) {
  const kind = url.indexOf('/book') >= 0 ? 'book' : 'image';
  const total = file.size, chunkSize = 1436 * 512;
  const key = JSON.stringify([kind, folder, file.name, total, file.lastModified]);
  let job = uploadJobs.get(key);
  const resuming = !!job;
  if (!job) {
    job = {id: Date.now().toString(36) + '-' + index + '-' + Math.random().toString(36).slice(2), offset: 0};
    uploadJobs.set(key, job);
  }
  let offset = job.offset, failures = 0, last = '', needStatus = resuming;
  seg.style.outline = '';
  seg.style.outlineOffset = '';
  fill.style.width = Math.min(95, offset * 95 / total || 0) + '%';
  try {
    if (!total || total > 0x7fffffff) {
      uploadJobs.delete(key);
      throw new Error('文件为空或超过 2 GiB 限制');
    }
    while (offset < total || needStatus) {
      try {
        if (needStatus) {
          const reply = await uploadStatus(job.id);
          offset = checkedUploadOffset(reply, total);
          job.offset = offset;
          needStatus = false;
          if (reply.complete) break;
        }
        const end = Math.min(total, offset + chunkSize);
        state.textContent = '正在发送第 ' + (index + 1) + ' / ' + count + ' 个文件';
        current.textContent = file.name + ' · 设备已确认 ' + Math.floor(offset * 100 / total) + '%';
        const reply = await uploadRequest('POST', '/upload/chunk', file.slice(offset, end), {
          'Content-Type': 'application/octet-stream', 'X-Upload-Kind': kind,
          'X-Upload-Id': job.id, 'X-Upload-Name': encodeURIComponent(file.name),
          'X-Upload-Folder': encodeURIComponent(folder || ''),
          'X-Upload-Offset': String(offset), 'X-Upload-Total': String(total)
        });
        const confirmed = checkedUploadOffset(reply, total);
        if (confirmed < end) throw new Error('设备尚未确认完整分块');
        offset = job.offset = confirmed;
        failures = 0;
        last = reply.message;
        const p = Math.floor(offset * 100 / total);
        fill.style.width = Math.min(95, p * .95) + '%';
        current.textContent = file.name + ' · 设备已确认 ' + p + '%';
      } catch (error) {
        // A request which never reached the device has no session yet. Only
        // retry from zero when no previous block has been confirmed.
        if (needStatus && error.status === 404 && job.offset === 0 && !resuming) {
          needStatus = false;
        } else if (error.status >= 400 && error.status < 500 && error.code !== 'offset') {
          if (error.code === 'cancelled' || error.code === 'missing' || error.code === 'invalid' ||
              (error.code === 'busy' && job.offset === 0)) uploadJobs.delete(key);
          throw error;
        } else {
          needStatus = true;
        }
        if (++failures > 3) throw error;
        state.textContent = '连接恢复中，第 ' + failures + ' / 3 次重试';
        await new Promise(resolve => setTimeout(resolve, 500 * failures));
      }
    }
    uploadRequest('POST', '/upload/ack', 'id=' + encodeURIComponent(job.id),
      {'Content-Type': 'application/x-www-form-urlencoded'}).catch(() => {});
    uploadJobs.delete(key);
    fill.style.width = '100%';
    return {ok: true, msg: file.name + '：' + (last || '完成')};
  } catch (error) {
    seg.style.outline = '3px solid #dc2626';
    seg.style.outlineOffset = '-3px';
    return {ok: false, cancelled: error.code === 'cancelled',
      msg: file.name + '：' + error.message};
  }
}
function bindUploadQueue(scope = document) {
  const forms = Array.from(scope.querySelectorAll('form'));
  const retry = document.getElementById('retry-uploads');
  let batch = [], running = false;

  async function process(items) {
    running = true;
    const controls = forms.flatMap(form => Array.from(form.elements));
    controls.forEach(control => control.disabled = true);
    retry.hidden = true;
    try {
      for (const item of items) {
        item.result = await sendOne(item.url, item.file, item.index, batch.length,
          item.fill, item.segment, item.folder);
        result.textContent = batch.filter(entry => entry.result)
          .map(entry => entry.result.msg).join('\n');
        if (item.result.cancelled) {
          state.textContent = '上传已取消';
          current.textContent = '已完成的文件会保留。';
          return;
        }
      }
      const failed = batch.filter(entry => !entry.result.ok).length;
      state.textContent = '完成 ' + (batch.length - failed) + ' / ' + batch.length + ' · 失败 ' + failed;
      current.textContent = failed ? '可重试失败项，已完成的文件会保留。' : '所有文件均已由设备确认保存。';
      retry.hidden = failed === 0;
    } finally {
      running = false;
      controls.forEach(control => control.disabled = false);
    }
  }

  retry.addEventListener('click', () => {
    if (running || retry.hidden) return;
    return process(batch.filter(item => !item.result.ok));
  });
  for (const form of forms) {
    form.addEventListener('submit', event => {
      event.preventDefault();
      if (running) return;
      const input = form.querySelector('input[type=file]');
      const files = Array.from(input.files);
      if (!files.length) return;
      const folder = form.querySelector('input[name=folder]')?.value.trim() || '';
      input.value = '';
      segments.textContent = legend.textContent = result.textContent = current.textContent = '';
      batch = files.map((file, index) => {
        const segment = document.createElement('div');
        const fill = document.createElement('div');
        const tag = document.createElement('span');
        const color = colors[index % colors.length];
        segment.className = 'seg';
        fill.className = 'fill';
        segment.style.flexGrow = String(Math.max(1, file.size));
        segment.style.flexBasis = '0';
        fill.style.background = color;
        segment.appendChild(fill);
        segments.appendChild(segment);
        tag.className = 'tag';
        tag.style.borderLeft = '6px solid ' + color;
        tag.textContent = (index + 1) + '. ' + file.name;
        legend.appendChild(tag);
        return {url: form.action, file, index, folder, fill, segment};
      });
      return process(batch);
    });
  }
}
)JS"
