"""Build the two-chapter reader regression EPUB, retaining the original text corpus."""
from pathlib import Path
from html import escape
import re, zipfile, posixpath, xml.etree.ElementTree as ET
from urllib.parse import unquote
HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
OUT=HERE/'output'; OUT.mkdir(exist_ok=True)
BOOK=OUT/'字体与排版综合测试-v2.epub'
css="""body { font-family:serif; line-height:1.6; } p { text-indent:2em; margin:0.7em 0; }
h1,h2,h3 { font-weight:normal; } h1 { font-size:1.5em; } h2 { font-size:1.3em; }
.plain { text-indent:0; } .indent { text-indent:2em; margin-left:1em; padding-left:1em; }
.bold { font-weight:bold; } .italic { font-style:italic; } .both { font-weight:700; font-style:oblique; }
.normal { font-weight:normal; font-style:normal; } .heavy { font-weight:900; }
.force { font-weight:bold !important; } .force { font-weight:normal; }
.under { text-decoration:underline; } .dotted { text-decoration:underline dotted; }
.dashed { text-decoration:underline dashed; } .over { text-decoration:overline; }
.strike { text-decoration:line-through; }
.icon { display:inline; height:1em; width:auto; vertical-align:middle; }
.plate { display:block; max-width:100%; height:auto; margin:1em auto; }
.small { font-size:0.75em; } .large { font-size:1.5em; }
figcaption { font-size:0.85em; text-align:center; }
a { color:inherit; } aside { margin:1em 0; } .notecontent { text-indent:0; }
"""
sections={1:[],2:[]}
def h(ch,id,title):
    sections[ch].append((id,title)); return f'<h2 id="{id}">{escape(title)}</h2>'
def p(text,cls=''): return f'<p'+(f' class="{cls}"' if cls else '')+'>'+text+'</p>'
def ref(id,href,label): return f'<a epub:type="noteref" role="doc-noteref" id="{id}" href="{href}"><sup>[{label}]</sup></a>'
def note(id,back,label,text):
    return f'<aside epub:type="footnote" role="doc-footnote" id="{id}"><p><a href="{back}">[{label}]</a> {text}</p></aside>'
def icon(name): return f'<img class="icon" src="images/{name}-motif-inline.png" alt="" title="{name} 行内图标"/>'
def doc(title,body,extra=''):
    return '<?xml version="1.0" encoding="utf-8"?>'+f'<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops" xml:lang="zh-CN" lang="zh-CN"><head><title>{title}</title><meta charset="utf-8"/><link rel="stylesheet" type="text/css" href="styles.css"/>{extra}</head><body>{body}</body></html>'
ch1='<h1 id="chapter1">第一章　文字与基础注释</h1>'
ch1+=p('测试日期：2026-10-20。建议分别用 60、80 字号阅读。先看普通文字，再检查第二章的样式与图片。缺字、复杂文字塑形、组合音标和表情是观察项，不代表当前字库全部支持。','plain')
original=(ROOT/'tool/SD_MIN/字体测试.txt').read_text(encoding='utf-8-sig')
index=0
for line in original.splitlines()[1:]:
    if not line.strip(): continue
    if re.match(r'^[一二三四五六]、',line):
        index+=1; ch1+=h(1,f'chars-{index}',line)
    else: ch1+=p(escape(line))
ch1+=h(1,'spacing','七、空白、换行与段落')
ch1+=p('普通空格：A B C；不换行空格：A&#160;B；全角空格：甲&#12288;乙；细空格：1&#8201;000；零宽空格：ab&#8203;cd。')
ch1+=p('这是同一段第一行。<br/>这是显式换行后的第二行。<br/>第三行继续，观察换行位置与行距。')
ch1+=p('本段检查首行缩进与左边距。文字较长时，后续行应保持左侧缩进，段落结束后恢复普通段落。'*3,'indent')
ch1+=p('缩进段之后恢复普通正文；不应沿用上一段的额外左边距。')
ch1+=h(1,'notes-basic','八、基础注释与旧格式')
ch1+=p('这句话带一条标准 EPUB 脚注'+ref('ref-1','#fn-1','1')+'。观察注号与正文衔接，以及注释区与正文的分隔。')
ch1+=p('这句话使用旧版 notecontent 注释格式<a id="ref-2" href="#fn-2"><sup>[2]</sup></a>，用于回归老书兼容性。')
ch1+=p('这一条只使用双向锚点<a id="ref-3" href="#fn-3"><sup>[3]</sup></a>，检查普通出版物的注释识别。')
ch1+=p('这里是普通章节链接：<a href="chapter2.xhtml#chapter2">前往第二章</a>。它不应被误识别为脚注。')
ch1+=note('fn-1','#ref-1','1','短注释：清晨的天空由深蓝转为浅灰。本注检查短注正文、编号和回链。')
ch1+='<p class="notecontent" id="fn-2"><a href="#ref-2">[2]</a> 旧格式注释：使用 notecontent 类，不依赖 EPUB 3 的 footnote 标记。</p>'
ch1+='<p><a id="fn-3" href="#ref-3">[3]</a> 双向锚点注释：正文注号与注释编号互相链接。</p>'
ch1+=note('fn-cross','chapter2.xhtml#ref-cross','8','跨章注释：这条定义放在第一章，但引用位于第二章。检查跨文件寻址、注释折叠和返回位置。')
ch2='<h1 id="chapter2">第二章　复杂排版与图文注释</h1>'
ch2+=p('每组先给观察目标，再给测试正文。图片来自提供的两份 DWG：原始组合用于大图，顶部星环与星芒用于行内小图。所有素材随书打包，无需联网。','plain')
ch2+=h(2,'sizes','一、大小字与字号边界')
ch2+=p('标题与正文应使用阅读器的两档字库。下面的 h3 是标题；正文随后恢复正常字号。')
ch2+='<h3>大字标题：春风又绿江南岸 Abc 123</h3>'
ch2+=p('正文小一档：春风又绿江南岸 Abc 123。标题不能让后续正文继续变大。')
ch2+=p('行内字号观察项：普通文字 <span class="large">一段大字</span> 普通文字 <span class="small">一段小字</span> 普通文字。')
ch2+=p('当前固件尚未接入任意行内 font-size；上一行的大字和小字可能都按正文显示，这是明确的能力边界，不作为回归失败。','plain')
ch2+=h(2,'styles','二、标签粗体、斜体与叠加')
for label,tag in [('普通','span'),('粗体 b','b'),('粗体 strong','strong'),('斜体 i','i'),('斜体 em','em')]:
    ch2+=p(f'{label}：<{tag}>春风又绿江南岸 Abc 123，Hello world.</{tag}>')
ch2+=p('粗斜体：<strong><em>春风又绿江南岸 Abc 123，Hello world.</em></strong>')
ch2+=p('普通→<b>粗体</b>→普通→<i>斜体</i>→普通→<b><i>粗斜体</i></b>→普通，观察样式边界是否擦掉相邻笔画。')
ch2+=h(2,'css','三、CSS、继承与恢复')
ch2+=p('外部 CSS：<span class="bold">粗体</span>；<span class="italic">斜体</span>；<span class="both">粗斜体</span>；恢复普通。')
ch2+=p('内联 CSS：<span style="font-weight:700; font-style:italic">粗斜体</span>；<span style="font-weight:400; font-style:normal">普通</span>。')
ch2+=p('<span class="both">外层粗斜体；<span style="font-weight:normal">内层仅斜体</span>；<span style="font-style:normal">内层仅粗体</span>；<span class="normal">内层完全普通</span>；回到外层粗斜体。</span> 最后完全普通。')
ch2+=p('<b>父层粗体，<span style="font-weight:inherit">继承粗体</span>，<span style="font-weight:initial">恢复普通</span>，再次粗体。</b>')
ch2+=p('数字字重：<span style="font-weight:500">500 普通</span>；<span style="font-weight:599">599 普通</span>；<span style="font-weight:600">600 粗体</span>；<span style="font-weight:900">900 粗体</span>。粗体只有一档。')
ch2+=p('优先级：<span class="force" style="font-weight:normal">外部 important 胜出：应为粗体</span>；<span class="force" style="font-weight:normal !important">内联 important 胜出：应为普通</span>。')
ch2+=h(2,'decorations','四、装饰线与高亮')
ch2+=p('<u>下划线</u>；<s>删除线</s>；<span class="over">上划线</span>；<span class="dotted">点状下划线</span>；<span class="dashed">虚线下划线</span>。')
ch2+=p('<mark>高亮普通文字</mark>；<mark><b>高亮粗体</b></mark>；<mark><i>高亮斜体</i></mark>；<u><b><i>下划线粗斜体</i></b></u>。')
ch2+=h(2,'inline','五、行内图片与文字衔接')
ch2+=p('星环图标在句中 '+icon('logo')+'，星芒图标接在后面 '+icon('dawn')+'。图片前后文字应连续，不应无故另起整页。')
ch2+=p('连续小图：'+icon('logo')+icon('dawn')+icon('logo')+'，随后恢复中文和 English 123。')
ch2+=p('<b>粗体文字夹图 '+icon('dawn')+' 再接粗体</b>；<i>斜体文字夹图 '+icon('logo')+' 再接斜体</i>。')
ch2+=p(('在一段较长的正文中插入图标，观察临近右边缘时的换行，文字与图片都不应越过正文边界。'+icon('dawn'))*5)
ch2+=h(2,'plates','六、独立大图、图注与恢复正文')
for name,caption in [('logo','logo_1e：星环、圆形与线条徽记的原始组合'),('dawn','晨昏线：星芒与波形的原始组合')]:
    ch2+=p('下面使用独立大图。观察完整比例、细线、页边界和图片前后的翻页。')
    ch2+=f'<figure><img class="plate" src="images/{name}.png" alt="{caption}"/><figcaption>{caption}。原 DWG 线稿，无填色重绘。</figcaption></figure>'
    ch2+=p('大图之后的正文应正常恢复。这里继续检查普通文字、<b>粗体</b>和<i>斜体</i>，避免图片页污染后续文本样式。')
ch2+=h(2,'notes-complex','七、复杂注释排版')
ch2+=p('短注紧接粗体：<b>星环与晨光</b>'+ref('ref-4','#fn-4','4')+'；下一条是斜体附近的长注：<i>漫长的地平线</i>'+ref('ref-5','#fn-5','5')+'。')
ch2+=p('同一句连续两条注释'+ref('ref-6','#fn-6','6')+ref('ref-7','#fn-7','7')+'，检查编号顺序与相邻注号间距。')
ch2+=p('这条注释的定义在第一章'+ref('ref-cross','chapter1.xhtml#fn-cross','8')+'，用于跨章测试。')
ch2+=p('行内图片之后 '+icon('dawn')+ref('ref-9','#fn-9','9')+' 立即接注释，再继续正文。')
ch2+=p('这里引用一条带多个段落的注释'+ref('ref-10','#fn-10','10')+'；当前注释可能被归并为纯文字，应至少保持内容顺序。')
ch2+=p('图注本身的注释见下面这一幅小幅独立图。')
ch2+='<figure><img class="plate" src="images/logo-motif.png" alt="星环局部"/><figcaption>星环局部图'+ref('ref-11','#fn-11','11')+'。</figcaption></figure>'
ch2+=p('图注中的注号列为观察项：检查图注收集流程是否保留注释关系。正文不应因此缺字或错页。','plain')
ch2+=h(2,'paging','八、跨行、跨页与注释压力')
for n in range(1,9):
    ch2+=p(f'压力段 {n}：'+('清晨的风经过书页，星环图标与文字交替出现。<b>粗体应加深笔画</b>，<i>斜体应保持字宽</i>，普通文字保持原来的排版。'*3)+(ref('ref-12','#fn-12','12') if n==5 else ''))
ch2+=p('测试结束。建议来回翻页，再切换 60/80 字号重测；记录注释是否挤压正文、图片是否遮挡文字、样式是否越界。')
ch2+=note('fn-4','#ref-4','4','短注：用于确认粗体正文之后的注号与注释正文正常。')
long='长注释用于检查多行换行、标点和正文剩余空间。注释应按原文顺序显示，不与页脚重叠，也不能把下一段正文覆盖。'
ch2+=note('fn-5','#ref-5','5',long*5+' English words: horizon, twilight, typography; 数值 12.50%、2026-10-20。')
ch2+=note('fn-6','#ref-6','6','连续注释中的第一条。')
ch2+=note('fn-7','#ref-7','7','连续注释中的第二条，长度稍长，用于检查同页多条注释的排列与间距。')
ch2+=note('fn-9','#ref-9','9','这条注释紧接行内星芒图标，图片不应吞掉注号。')
ch2+='<aside epub:type="footnote" role="doc-footnote" id="fn-10"><p><a href="#ref-10">[10]</a> 多段注释第一段：先阅读这一段。</p><p>第二段：<b>粗体片段</b>和<i>斜体片段</i>。注释中的富文本样式是观察项，不保证与正文一致。</p><p>第三段：结束，检查内容是否完整。</p></aside>'
ch2+=note('fn-11','#ref-11','11','图注中的注释，用于观察图片标题收集与注释解析之间的衔接。')
ch2+=note('fn-12','#ref-12','12','跨页压力注释：所在段落较长，实际落在哪一页取决于设备字号。'+long*2)
files={'OEBPS/styles.css':css.encode(),'OEBPS/chapter1.xhtml':doc('第一章 文字与基础注释',ch1).encode(),'OEBPS/chapter2.xhtml':doc('第二章 复杂排版与图文注释',ch2).encode()}
nav='<nav epub:type="toc" id="toc"><h1>字体与排版综合测试 v2</h1><ol>'
for ch,title in [(1,'第一章 文字与基础注释'),(2,'第二章 复杂排版与图文注释')]:
    nav+=f'<li><a href="chapter{ch}.xhtml#chapter{ch}">{title}</a><ol>'
    for id,label in sections[ch]: nav+=f'<li><a href="chapter{ch}.xhtml#{id}">{escape(label)}</a></li>'
    nav+='</ol></li>'
nav+='</ol></nav>'; files['OEBPS/nav.xhtml']=doc('目录',nav).encode()
ncx='<?xml version="1.0" encoding="utf-8"?><ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1"><head><meta name="dtb:uid" content="urn:uuid:ce681c58-b1d4-4d78-a4ea-b777f772c020"/></head><docTitle><text>字体与排版综合测试 v2</text></docTitle><navMap>'
order=0
for ch,title in [(1,'第一章 文字与基础注释'),(2,'第二章 复杂排版与图文注释')]:
    order+=1; ncx+=f'<navPoint id="ch{ch}" playOrder="{order}"><navLabel><text>{title}</text></navLabel><content src="chapter{ch}.xhtml#chapter{ch}"/>'
    for id,label in sections[ch]:
        order+=1; ncx+=f'<navPoint id="{id}" playOrder="{order}"><navLabel><text>{escape(label)}</text></navLabel><content src="chapter{ch}.xhtml#{id}"/></navPoint>'
    ncx+='</navPoint>'
ncx+='</navMap></ncx>'; files['OEBPS/toc.ncx']=ncx.encode()
images=['logo.png','dawn.png','logo-motif.png','logo-motif-inline.png','dawn-motif-inline.png']
for name in images: files['OEBPS/images/'+name]=(HERE/'assets'/name).read_bytes()
files['OEBPS/images/cover-dawn.png']=(HERE/'assets/dawn.png').read_bytes()
manifest='<item id="cover-image" href="images/cover-dawn.png" media-type="image/png" properties="cover-image"/><item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/><item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/><item id="css" href="styles.css" media-type="text/css"/>'
for ch in (1,2): manifest+=f'<item id="ch{ch}" href="chapter{ch}.xhtml" media-type="application/xhtml+xml"/>'
for i,name in enumerate(images): manifest+=f'<item id="image{i}" href="images/{name}" media-type="image/png"/>'
files['OEBPS/content.opf']=f'''<?xml version="1.0" encoding="utf-8"?><package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="bookid" xml:lang="zh-CN"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:identifier id="bookid">urn:uuid:ce681c58-b1d4-4d78-a4ea-b777f772c020</dc:identifier><dc:title>字体与排版综合测试 v2</dc:title><dc:language>zh-CN</dc:language><dc:creator>阅读器测试样本</dc:creator><meta name="cover" content="cover-image"/><meta property="dcterms:modified">2026-10-20T00:00:00Z</meta></metadata><manifest>{manifest}</manifest><spine toc="ncx"><itemref idref="ch1"/><itemref idref="ch2"/></spine></package>'''.encode()
files['META-INF/container.xml']=b'<?xml version="1.0"?><container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0"><rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles></container>'
# Validate XML, IDs, every packaged link and fragment before writing.
trees={name:ET.fromstring(data) for name,data in files.items() if name.endswith(('.xhtml','.opf','.ncx','.xml'))}
ids={}
for name,tree in trees.items():
    all_ids=[el.attrib['id'] for el in tree.iter() if 'id' in el.attrib]
    assert len(all_ids)==len(set(all_ids)),name
    ids[name]=set(all_ids)
links=0
for name,tree in trees.items():
    for el in tree.iter():
        for attr in ('href','src'):
            link=el.get(attr)
            if link is None: continue
            target,sep,frag=unquote(link).partition('#')
            resolved=posixpath.normpath(posixpath.join(posixpath.dirname(name),target)) if target else name
            assert resolved in files,(name,link)
            if frag: assert frag in ids[resolved],(name,link)
            links+=1
with zipfile.ZipFile(BOOK,'w') as z:
    z.writestr('mimetype','application/epub+zip',compress_type=zipfile.ZIP_STORED)
    for name,data in files.items(): z.writestr(name,data,compress_type=zipfile.ZIP_DEFLATED)
with zipfile.ZipFile(BOOK) as z:
    assert z.testzip() is None and z.infolist()[0].filename=='mimetype'
for name,data in files.items():
    path=OUT/'unpacked'/name; path.parent.mkdir(parents=True,exist_ok=True); path.write_bytes(data)
print(f'PASS: full dawn logo cover; 2 spine chapters, {len(sections[1])+len(sections[2])} sections, {links} links validated, {len(images)} PNG assets')
print(BOOK)
