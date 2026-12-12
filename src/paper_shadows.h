R"PAPER(
(() => {
  function svg(tag, parent, attributes = {}) {
    const node = document.createElementNS('http://www.w3.org/2000/svg', tag);
    for (const [key, value] of Object.entries(attributes)) node.setAttribute(key, value);
    parent.append(node);
    return node;
  }
  const layer = svg('svg', document.body, {class: 'paper-shadows', 'aria-hidden': 'true'});
  const root = document.querySelector('.shell');
  const sources = ':scope > header,nav,.subnav,.rhythm,.preview,.cover-preview-card';
  let blocks = [], pending = false;
  // Each ink cancels in pairs. Paint surviving tails from top to bottom.
  const cuts = ['ink', 'wine'].map(name => {
    const clip = svg('clipPath', layer, {id: 'paper-' + name});
    return svg('path', clip, {'clip-rule': 'evenodd'});
  });
  const paint = svg('g', layer);
  function rebuild(elements) {
    paint.replaceChildren();
    blocks = elements.map(el => {
      const wine = el.matches('.preview,.cover-preview-card');
      const tail = svg('path', paint, {
        class: wine ? 'red-shadow' : '',
        'clip-path': wine ? 'url(#paper-wine)' : 'url(#paper-ink)'
      });
      return {el, tail, color: Number(wine)};
    });
  }
  function draw() {
    pending = false;
    const origin = layer.getBoundingClientRect();
    const length = origin.width;
    const paths = ['', ''];
    const ordered = blocks.map(block => ({...block, box: block.el.getBoundingClientRect()}))
      .sort((a, b) => a.box.top - b.box.top);
    for (const [i, {box, tail, color}] of ordered.entries()) {
      if (paint.children[i] !== tail) paint.insertBefore(tail, paint.children[i]);
      const right = box.right - origin.left, top = box.top - origin.top;
      const d = !box.width || !box.height ? '' :
        'M' + right + ' ' + top + 'l' + length + ' ' + length +
        'v' + box.height + 'h-' + box.width + 'l-' + length + ' -' + length +
        'H' + right + 'Z';
      tail.setAttribute('d', d);
      paths[color] += d;
    }
    cuts.forEach((cut, i) => cut.setAttribute('d', paths[i]));
  }
  function schedule() {
    if (!pending) requestAnimationFrame(draw);
    pending = true;
  }
  const sizes = new ResizeObserver(draw);
  function sync() {
    const elements = [...root.querySelectorAll(sources)];
    if (elements.length !== blocks.length || elements.some((el, i) => el !== blocks[i].el)) {
      rebuild(elements);
      sizes.disconnect();
      sizes.observe(document.body);
      elements.forEach(el => sizes.observe(el));
    }
    schedule();
  }
  new MutationObserver(sync).observe(root, {
    subtree: true, childList: true, attributes: true, attributeFilter: ['hidden', 'open']
  });
  window.addEventListener('scroll', () => {
    if (root.querySelector('.preview,.cover-preview-card')) schedule();
  }, {passive: true});
  sync();
})();
)PAPER"
