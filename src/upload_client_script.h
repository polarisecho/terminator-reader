// JavaScript literal included inside send_transfer_page.
R"JS(
const uploadJobs = new Map();
function uploadRequest(method, url, blob, headers, onProgress) {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    xhr.open(method, url);
    xhr.timeout = method === 'GET' ? 10000 : 30000;
    Object.entries(headers || {}).forEach(([key, value]) => xhr.setRequestHeader(key, value));
    if (onProgress) xhr.upload.onprogress = onProgress;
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
        const end = Math.min(total, offset + chunkSize), base = offset;
        state.textContent = '正在发送第 ' + (index + 1) + ' / ' + count + ' 个文件';
        const reply = await uploadRequest('POST', '/upload/chunk', file.slice(offset, end), {
          'Content-Type': 'application/octet-stream', 'X-Upload-Kind': kind,
          'X-Upload-Id': job.id, 'X-Upload-Name': encodeURIComponent(file.name),
          'X-Upload-Folder': encodeURIComponent(folder || ''),
          'X-Upload-Offset': String(offset), 'X-Upload-Total': String(total)
        }, e => {
          if (e.lengthComputable) {
            const p = Math.round((base + e.loaded) * 100 / total);
            fill.style.width = Math.min(95, p * .95) + '%';
            current.textContent = file.name + ' · 手机已发送 ' + p + '%';
          }
        });
        const confirmed = checkedUploadOffset(reply, total);
        if (confirmed < end) throw new Error('设备尚未确认完整分块');
        offset = job.offset = confirmed;
        failures = 0;
        last = reply.message;
        const p = Math.round(offset * 100 / total);
        fill.style.width = Math.min(95, p * .95) + '%';
        current.textContent = file.name + ' · 设备已写入 ' + p + '%';
      } catch (error) {
        // A request which never reached the device has no session yet. Only
        // retry from zero when no previous block has been confirmed.
        if (needStatus && error.status === 404 && job.offset === 0 && !resuming) {
          needStatus = false;
        } else if (error.status >= 400 && error.status < 500 && error.code !== 'offset') {
          if (error.code === 'missing' || error.code === 'invalid' ||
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
    return {ok: true, msg: last || file.name + '：完成'};
  } catch (error) {
    seg.style.outline = '3px solid #dc2626';
    seg.style.outlineOffset = '-3px';
    return {ok: false, msg: file.name + '：' + error.message};
  }
}
)JS"
