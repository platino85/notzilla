/* NotZilla 98 - domlite.js
 * DOM minimo per eseguire gli script di una pagina e ottenere un'istantanea HTML.
 * Modello "a fotografia": si carica la pagina, si eseguono gli script, i timer e le
 * richieste (con tetti), poi si serializza il documento e lo si passa al motore
 * di rendering classico di NotZilla. Niente layout, niente CSS calcolato.
 * Host (C) fornisce: __nz.fetch(url) -> stringa | null, __nz.log(s), __nz.base.
 */
(function (G) {
'use strict';
var host = G.__nz;
var VOID = {area:1,base:1,br:1,col:1,embed:1,hr:1,img:1,input:1,link:1,meta:1,param:1,source:1,track:1,wbr:1};
var RAW = {script:1,style:1,textarea:1,title:1};
var ENT = {amp:'&',lt:'<',gt:'>',quot:'"',apos:"'",nbsp:' ',copy:'©',reg:'®',hellip:'…',mdash:'—',ndash:'–',laquo:'«',raquo:'»',egrave:'è',eacute:'é',agrave:'à',ograve:'ò',ugrave:'ù',igrave:'ì',euro:'€'};

function decode(s) {
  if (s.indexOf('&') < 0) return s;
  return s.replace(/&(#x[0-9a-fA-F]+|#[0-9]+|[a-zA-Z]+);?/g, function (m, e) {
    if (e[0] === '#') {
      var n = e[1] === 'x' || e[1] === 'X' ? parseInt(e.slice(2), 16) : parseInt(e.slice(1), 10);
      return n > 0 && n < 0x110000 ? String.fromCodePoint(n) : m;
    }
    return ENT.hasOwnProperty(e) ? ENT[e] : m;
  });
}
function escText(s) { return s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;'); }
function escAttr(s) { return s.replace(/&/g, '&amp;').replace(/"/g, '&quot;'); }

/* ---------------- nodi ---------------- */
function Node() {}
Node.ELEMENT_NODE = 1; Node.TEXT_NODE = 3; Node.COMMENT_NODE = 8; Node.DOCUMENT_NODE = 9; Node.DOCUMENT_FRAGMENT_NODE = 11;
var NP = Node.prototype;
NP.parentNode = null; NP.ownerDocument = null;
function initNode(n, type, name, doc) { n.nodeType = type; n.nodeName = name; n.childNodes = []; n.ownerDocument = doc; n._ls = null; }
Object.defineProperties(NP, {
  firstChild: { get: function () { return this.childNodes[0] || null; } },
  lastChild: { get: function () { var c = this.childNodes; return c[c.length - 1] || null; } },
  parentElement: { get: function () { var p = this.parentNode; return p && p.nodeType === 1 ? p : null; } },
  nextSibling: { get: function () { var p = this.parentNode; if (!p) return null; var c = p.childNodes; return c[c.indexOf(this) + 1] || null; } },
  previousSibling: { get: function () { var p = this.parentNode; if (!p) return null; var c = p.childNodes; var i = c.indexOf(this); return i > 0 ? c[i - 1] : null; } },
  children: { get: function () { return this.childNodes.filter(function (n) { return n.nodeType === 1; }); } },
  firstElementChild: { get: function () { return this.children[0] || null; } },
  lastElementChild: { get: function () { var c = this.children; return c[c.length - 1] || null; } },
  childElementCount: { get: function () { return this.children.length; } },
  nextElementSibling: { get: function () { var n = this.nextSibling; while (n && n.nodeType !== 1) n = n.nextSibling; return n; } },
  previousElementSibling: { get: function () { var n = this.previousSibling; while (n && n.nodeType !== 1) n = n.previousSibling; return n; } },
  isConnected: { get: function () { var n = this; while (n.parentNode) n = n.parentNode; return n.nodeType === 9; } },
  textContent: {
    get: function () {
      if (this.nodeType === 3 || this.nodeType === 8) return this.data;
      var s = ''; for (var i = 0; i < this.childNodes.length; i++) { var c = this.childNodes[i]; if (c.nodeType !== 8) s += c.textContent; } return s;
    },
    set: function (v) {
      if (this.nodeType === 3 || this.nodeType === 8) { this.data = String(v); return; }
      this._clear(); if (v !== '' && v != null) this.appendChild(this.ownerDocument.createTextNode(String(v)));
    }
  },
  nodeValue: { get: function () { return this.nodeType === 3 || this.nodeType === 8 ? this.data : null; }, set: function (v) { if (this.nodeType === 3 || this.nodeType === 8) this.data = String(v); } }
});
NP._clear = function () { for (var i = 0; i < this.childNodes.length; i++) this.childNodes[i].parentNode = null; this.childNodes = []; };
NP._detach = function () { var p = this.parentNode; if (p) { var c = p.childNodes; c.splice(c.indexOf(this), 1); this.parentNode = null; } };
NP.appendChild = function (n) { return this.insertBefore(n, null); };
NP.insertBefore = function (n, ref) {
  if (n.nodeType === 11) { var k = n.childNodes.slice(); for (var i = 0; i < k.length; i++) this.insertBefore(k[i], ref); return n; }
  n._detach(); n.parentNode = this;
  var c = this.childNodes, at = ref ? c.indexOf(ref) : -1;
  if (at < 0) c.push(n); else c.splice(at, 0, n);
  if (n.nodeType === 1 && n.nodeName === 'SCRIPT' && G.__nzDoc && G.__nzDoc._loaded && n.isConnected) G.__nzDoc._runDynScript(n);
  return n;
};
NP.removeChild = function (n) { if (n.parentNode !== this) throw new Error('NotFoundError'); n._detach(); return n; };
NP.replaceChild = function (n, old) { this.insertBefore(n, old); return this.removeChild(old); };
NP.remove = function () { this._detach(); };
NP.append = function () { for (var i = 0; i < arguments.length; i++) { var a = arguments[i]; this.appendChild(typeof a === 'object' ? a : this.ownerDocument.createTextNode(String(a))); } };
NP.prepend = function () { var f = this.firstChild; for (var i = 0; i < arguments.length; i++) { var a = arguments[i]; this.insertBefore(typeof a === 'object' ? a : this.ownerDocument.createTextNode(String(a)), f); } };
NP.replaceChildren = function () { this._clear(); this.append.apply(this, arguments); };
NP.hasChildNodes = function () { return this.childNodes.length > 0; };
NP.contains = function (n) { while (n) { if (n === this) return true; n = n.parentNode; } return false; };
NP.cloneNode = function (deep) {
  var d = this.ownerDocument, c;
  if (this.nodeType === 3) return d.createTextNode(this.data);
  if (this.nodeType === 8) return d.createComment(this.data);
  if (this.nodeType === 11) c = d.createDocumentFragment();
  else { c = d.createElement(this.localName); for (var k in this._a) c._a[k] = this._a[k]; }
  if (deep) for (var i = 0; i < this.childNodes.length; i++) c.appendChild(this.childNodes[i].cloneNode(true));
  return c;
};
/* eventi */
NP.addEventListener = function (t, f, o) { if (!f) return; var l = this._ls || (this._ls = {}); (l[t] || (l[t] = [])).push({ f: f, once: !!(o && o.once) }); };
NP.removeEventListener = function (t, f) { var l = this._ls && this._ls[t]; if (!l) return; for (var i = 0; i < l.length; i++) if (l[i].f === f) { l.splice(i, 1); return; } };
NP.dispatchEvent = function (ev) {
  ev.target = ev.target || this;
  var path = [], n = this; while (n) { path.push(n); n = n.parentNode || (n.nodeType === 9 ? G : null); if (n === G) { path.push(G); break; } }
  for (var i = 0; i < path.length; i++) {
    var t = path[i]; if (i > 0 && !ev.bubbles) break;
    ev.currentTarget = t; var l = t._ls && t._ls[ev.type];
    if (l) { l = l.slice(); for (var j = 0; j < l.length; j++) { if (l[j].once) t.removeEventListener(ev.type, l[j].f); try { var f = l[j].f; (typeof f === 'function' ? f : f.handleEvent).call(t, ev); } catch (e) { reportError(e); } } }
    var h = t['on' + ev.type]; if (typeof h === 'function') { try { h.call(t, ev); } catch (e) { reportError(e); } }
    if (ev._stop) break;
  }
  return !ev.defaultPrevented;
};

function Text(d, s) { initNode(this, 3, '#text', d); this.data = s; }
Text.prototype = Object.create(NP); Text.prototype.constructor = Text;
Object.defineProperty(Text.prototype, 'length', { get: function () { return this.data.length; } });
function Comment(d, s) { initNode(this, 8, '#comment', d); this.data = s; }
Comment.prototype = Object.create(NP); Comment.prototype.constructor = Comment;
function DocumentFragment(d) { initNode(this, 11, '#document-fragment', d); }
DocumentFragment.prototype = Object.create(NP); DocumentFragment.prototype.constructor = DocumentFragment;

/* ---------------- elementi ---------------- */
function Element(d, tag) { initNode(this, 1, tag.toUpperCase(), d); this.localName = tag.toLowerCase(); this._a = {}; this._st = null; }
var EP = Element.prototype = Object.create(NP); EP.constructor = Element;
function HTMLElement() {} HTMLElement.prototype = EP; /* per instanceof */
EP.getAttribute = function (k) { k = String(k).toLowerCase(); if (k === 'style' && this._st) this._a.style = this._st._css(); return this._a.hasOwnProperty(k) ? this._a[k] : null; };
EP.setAttribute = function (k, v) { k = String(k).toLowerCase(); this._a[k] = String(v); if (k === 'style' && this._st) this._st._parse(String(v)); };
EP.removeAttribute = function (k) { k = String(k).toLowerCase(); delete this._a[k]; if (k === 'style') this._st = null; };
EP.hasAttribute = function (k) { return this._a.hasOwnProperty(String(k).toLowerCase()); };
EP.toggleAttribute = function (k, f) { var h = this.hasAttribute(k); if (f === undefined) f = !h; if (f) this.setAttribute(k, ''); else this.removeAttribute(k); return f; };
EP.getAttributeNames = function () { return Object.keys(this._a); };
Object.defineProperty(EP, 'attributes', { get: function () { var a = this._a, r = Object.keys(a).map(function (k) { return { name: k, value: a[k], specified: true }; });
  r.forEach(function (o) { r[o.name] = o; }); r.getNamedItem = function (k) { return r[String(k).toLowerCase()] || null; }; r.item = function (i) { return r[i] || null; }; return r; } });
Object.defineProperty(EP, 'tagName', { get: function () { return this.nodeName; } });
function reflect(prop, attr) { Object.defineProperty(EP, prop, { get: function () { var v = this.getAttribute(attr); return v == null ? '' : v; }, set: function (v) { this.setAttribute(attr, v); } }); }
reflect('id', 'id'); reflect('className', 'class'); reflect('title', 'title'); reflect('name', 'name'); reflect('type', 'type');
reflect('alt', 'alt'); reflect('rel', 'rel'); reflect('target', 'target'); reflect('placeholder', 'placeholder'); reflect('lang', 'lang');
['href', 'src', 'action'].forEach(function (p) {
  Object.defineProperty(EP, p, { get: function () { var v = this.getAttribute(p); return v == null ? '' : resolveURL(v, G.__nzDoc.URL); }, set: function (v) { this.setAttribute(p, v); } });
});
['hidden', 'disabled', 'checked', 'selected', 'async', 'defer'].forEach(function (p) {
  Object.defineProperty(EP, p, { get: function () { return this.hasAttribute(p); }, set: function (v) { this.toggleAttribute(p, !!v); } });
});
Object.defineProperty(EP, 'value', {
  get: function () { if (this.localName === 'textarea') return this.textContent; var v = this.getAttribute('value'); return v == null ? '' : v; },
  set: function (v) { if (this.localName === 'textarea') this.textContent = v; else this.setAttribute('value', v); }
});
Object.defineProperty(EP, 'dataset', { get: function () {
  var el = this; return new Proxy({}, {
    get: function (t, k) { return typeof k === 'string' ? (el.getAttribute('data-' + k.replace(/[A-Z]/g, function (c) { return '-' + c.toLowerCase(); })) || undefined) : undefined; },
    set: function (t, k, v) { el.setAttribute('data-' + String(k).replace(/[A-Z]/g, function (c) { return '-' + c.toLowerCase(); }), v); return true; }
  });
} });
Object.defineProperty(EP, 'classList', { get: function () {
  var el = this; function list() { return (el.getAttribute('class') || '').split(/\s+/).filter(Boolean); }
  function set(l) { el.setAttribute('class', l.join(' ')); }
  return {
    contains: function (c) { return list().indexOf(c) >= 0; },
    add: function () { var l = list(); for (var i = 0; i < arguments.length; i++) if (l.indexOf(arguments[i]) < 0) l.push(arguments[i]); set(l); },
    remove: function () { var a = Array.prototype.slice.call(arguments); set(list().filter(function (c) { return a.indexOf(c) < 0; })); },
    toggle: function (c, f) { var h = this.contains(c); if (f === undefined) f = !h; if (f) this.add(c); else this.remove(c); return f; },
    replace: function (a, b) { set(list().map(function (c) { return c === a ? b : c; })); },
    item: function (i) { return list()[i] || null; },
    get length() { return list().length; },
    toString: function () { return el.className; }
  };
} });
/* style: oggetto che si riscrive nell'attributo style */
function Style(el) { this._el = el; this._p = {}; }
Style.prototype._parse = function (s) { var p = this._p = {}; s.split(';').forEach(function (d) { var i = d.indexOf(':'); if (i > 0) p[d.slice(0, i).trim().toLowerCase()] = d.slice(i + 1).trim(); }); };
Style.prototype._css = function () { var p = this._p; return Object.keys(p).filter(function (k) { return p[k] !== ''; }).map(function (k) { return k + ': ' + p[k]; }).join('; '); };
Style.prototype.setProperty = function (k, v) { this._p[k] = v == null ? '' : String(v); this._el._a.style = this._css(); };
Style.prototype.getPropertyValue = function (k) { return this._p[k] || ''; };
Style.prototype.removeProperty = function (k) { var v = this._p[k] || ''; delete this._p[k]; this._el._a.style = this._css(); return v; };
Object.defineProperty(Style.prototype, 'cssText', { get: function () { return this._css(); }, set: function (v) { this._parse(String(v)); this._el._a.style = this._css(); } });
var styleProxy = { get: function (t, k) { if (k in t) return t[k]; if (typeof k !== 'string') return undefined; return t._p[k.replace(/[A-Z]/g, function (c) { return '-' + c.toLowerCase(); })] || ''; },
                   set: function (t, k, v) { if (k[0] === '_') { t[k] = v; return true; } t.setProperty(String(k).replace(/[A-Z]/g, function (c) { return '-' + c.toLowerCase(); }), v); return true; } };
Object.defineProperty(EP, 'style', { get: function () {
  if (!this._st) { var s = new Style(this); if (this._a.style) s._parse(this._a.style); this._st = new Proxy(s, styleProxy); }
  return this._st;
} });
Object.defineProperty(EP, 'innerHTML', {
  get: function () { var s = ''; for (var i = 0; i < this.childNodes.length; i++) s += serialize(this.childNodes[i], this.localName); return s; },
  set: function (v) { this._clear(); parseInto(this.ownerDocument, String(v), this); }
});
Object.defineProperty(EP, 'outerHTML', { get: function () { return serialize(this, ''); } });
Object.defineProperty(EP, 'innerText', { get: function () { return this.textContent; }, set: function (v) { this.textContent = v; } });
EP.insertAdjacentHTML = function (pos, html) {
  var f = this.ownerDocument.createDocumentFragment(); parseInto(this.ownerDocument, String(html), f);
  pos = String(pos).toLowerCase();
  if (pos === 'beforebegin') this.parentNode.insertBefore(f, this);
  else if (pos === 'afterbegin') this.insertBefore(f, this.firstChild);
  else if (pos === 'beforeend') this.appendChild(f);
  else if (pos === 'afterend') this.parentNode.insertBefore(f, this.nextSibling);
};
EP.insertAdjacentElement = function (pos, el) { var f = this.ownerDocument.createDocumentFragment(); f.appendChild(el); this.insertAdjacentHTML(pos, ''); pos = String(pos).toLowerCase();
  if (pos === 'beforebegin') this.parentNode.insertBefore(el, this); else if (pos === 'afterbegin') this.insertBefore(el, this.firstChild);
  else if (pos === 'beforeend') this.appendChild(el); else this.parentNode.insertBefore(el, this.nextSibling); return el; };
EP.getBoundingClientRect = function () { return { x: 0, y: 0, top: 0, left: 0, right: 0, bottom: 0, width: 0, height: 0 }; };
EP.focus = EP.blur = EP.click = EP.scrollIntoView = function () {};
Object.defineProperties(EP, { offsetWidth: { value: 0 }, offsetHeight: { value: 0 }, clientWidth: { value: 0 }, clientHeight: { value: 0 }, scrollTop: { value: 0, writable: true } });

/* ricerca */
function walk(root, fn) { var c = root.childNodes; for (var i = 0; i < c.length; i++) { var n = c[i]; if (n.nodeType === 1) { if (fn(n)) return n; var r = walk(n, fn); if (r) return r; } } return null; }
function collect(root, fn) { var out = []; walk(root, function (n) { if (fn(n)) out.push(n); return false; }); return out; }
NP.getElementsByTagName = function (t) { t = String(t).toLowerCase(); return collect(this, function (n) { return t === '*' || n.localName === t; }); };
NP.getElementsByClassName = function (c) { var w = String(c).split(/\s+/).filter(Boolean); return collect(this, function (n) { var l = ' ' + (n._a['class'] || '') + ' '; return w.every(function (x) { return l.indexOf(' ' + x + ' ') >= 0; }); }); };
NP.querySelectorAll = function (s) { var sel = compileSel(s); var self = this; return collect(this, function (n) { return sel(n, self); }); };
NP.querySelector = function (s) { var sel = compileSel(s); var self = this; return walk(this, function (n) { return sel(n, self); }); };
EP.matches = function (s) { return compileSel(s)(this, null); };
EP.closest = function (s) { var sel = compileSel(s), n = this; while (n && n.nodeType === 1) { if (sel(n, null)) return n; n = n.parentNode; } return null; };

/* selettori CSS semplici: tag, #id, .classe, [attr], [attr=v|^=|$=|*=|~=], :first-child, :last-child, :not(x),
   combinatori ' ' e '>', liste con ','. Basta per jQuery-lite e per la maggior parte degli script di pagina. */
var selCache = {};
function compileSel(s) {
  s = String(s).trim(); if (selCache[s]) return selCache[s];
  var groups = splitTop(s, ',').map(function (g) { return parseComplex(g.trim()); });
  var f = function (n, scope) { for (var i = 0; i < groups.length; i++) if (groups[i](n, scope)) return true; return false; };
  return (selCache[s] = f);
}
function splitTop(s, ch) { var out = [], d = 0, q = 0, cur = ''; for (var i = 0; i < s.length; i++) { var c = s[i]; if (c === '(' || c === '[') d++; else if (c === ')' || c === ']') d--; if (c === ch && d === 0) { out.push(cur); cur = ''; } else cur += c; } out.push(cur); return out; }
function parseComplex(g) {
  var toks = g.replace(/\s*>\s*/g, ' > ').split(/\s+/).filter(Boolean), parts = [], comb = ' ';
  for (var i = 0; i < toks.length; i++) { if (toks[i] === '>') { comb = '>'; continue; } parts.push({ c: comb, m: parseCompound(toks[i]) }); comb = ' '; }
  if (!parts.length) throw new SyntaxError('selettore non valido: ' + g);
  return function (n) { return matchFrom(parts, parts.length - 1, n); };
}
function matchFrom(parts, i, n) {
  if (!parts[i].m(n)) return false; if (i === 0) return true;
  var p = n.parentNode;
  if (parts[i].c === '>') return p && p.nodeType === 1 && matchFrom(parts, i - 1, p);
  while (p && p.nodeType === 1) { if (matchFrom(parts, i - 1, p)) return true; p = p.parentNode; }
  return false;
}
function parseCompound(t) {
  var tests = [], re = /^(\*|[a-zA-Z][\w-]*)|#([\w-]+)|\.([\w-]+)|\[\s*([\w-]+)\s*(?:([~^$*|]?=)\s*(?:"([^"]*)"|'([^']*)'|([^\]\s]*)))?\s*\]|:([\w-]+)(?:\(([^)]*)\))?/g, m, pos = 0;
  while (pos < t.length) {
    re.lastIndex = pos; m = re.exec(t); if (!m || m.index !== pos) throw new SyntaxError('selettore non supportato: ' + t);
    pos = re.lastIndex;
    if (m[1]) { var tag = m[1].toLowerCase(); if (tag !== '*') tests.push(function (n) { return n.localName === tag; }); }
    else if (m[2]) { var id = m[2]; tests.push(function (n) { return n._a.id === id; }); }
    else if (m[3]) { var cl = ' ' + m[3] + ' '; tests.push(function (n) { return (' ' + (n._a['class'] || '') + ' ').replace(/\s+/g, ' ').indexOf(cl) >= 0; }); }
    else if (m[4]) { (function (k, op, v) { tests.push(function (n) { var a = n.getAttribute(k); if (a == null) return false; if (!op) return true;
        switch (op) { case '=': return a === v; case '^=': return a.indexOf(v) === 0; case '$=': return a.slice(-v.length) === v; case '*=': return a.indexOf(v) >= 0;
          case '~=': return (' ' + a + ' ').indexOf(' ' + v + ' ') >= 0; case '|=': return a === v || a.indexOf(v + '-') === 0; } return false; }); })(m[4].toLowerCase(), m[5], m[6] != null ? m[6] : m[7] != null ? m[7] : m[8]); }
    else if (m[9]) { (function (ps, arg) {
        if (ps === 'first-child') tests.push(function (n) { return !n.previousElementSibling; });
        else if (ps === 'last-child') tests.push(function (n) { return !n.nextElementSibling; });
        else if (ps === 'not') { var s = compileSel(arg); tests.push(function (n) { return !s(n, null); }); }
        else if (ps === 'checked' || ps === 'disabled') tests.push(function (n) { return n.hasAttribute(ps); });
        else throw new SyntaxError('pseudo-classe non supportata: ' + ps); })(m[9], m[10]); }
  }
  return function (n) { if (n.nodeType !== 1) return false; for (var i = 0; i < tests.length; i++) if (!tests[i](n)) return false; return true; };
}

/* ---------------- parser HTML (tollerante, senza albero di errori HTML5) ---------------- */
var IMPLIED_CLOSE = { p: { p:1,div:1,ul:1,ol:1,table:1,h1:1,h2:1,h3:1,h4:1,h5:1,h6:1,pre:1,form:1,section:1,article:1,header:1,footer:1,nav:1,blockquote:1 },
  li: { li:1 }, option: { option:1 }, tr: { tr:1 }, td: { td:1,th:1,tr:1 }, th: { td:1,th:1,tr:1 }, dt: { dt:1,dd:1 }, dd: { dt:1,dd:1 } };
function parseInto(doc, html, parent) {
  var stack = [parent], i = 0, L = html.length;
  function top() { return stack[stack.length - 1]; }
  function text(s) { if (s) top().appendChild(new Text(doc, decode(s))); }
  while (i < L) {
    var lt = html.indexOf('<', i);
    if (lt < 0) { text(html.slice(i)); break; }
    if (lt > i) text(html.slice(i, lt));
    i = lt;
    if (html.startsWith('<!--', i)) { var e = html.indexOf('-->', i + 4); if (e < 0) e = L; top().appendChild(new Comment(doc, html.slice(i + 4, e))); i = e + 3; continue; }
    if (html[i + 1] === '!' || html[i + 1] === '?') { var e2 = html.indexOf('>', i); i = e2 < 0 ? L : e2 + 1; continue; }
    if (html[i + 1] === '/') {
      var m = /^<\/([a-zA-Z][\w:-]*)\s*>/.exec(html.slice(i, i + 64));
      if (!m) { text('<'); i++; continue; }
      var tn = m[1].toLowerCase(); i += m[0].length;
      for (var k = stack.length - 1; k > 0; k--) if (stack[k].localName === tn) { stack.length = k; break; }
      continue;
    }
    var tm = /^<([a-zA-Z][\w:-]*)/.exec(html.slice(i, i + 64));
    if (!tm) { text('<'); i++; continue; }
    var tag = tm[1].toLowerCase(); i += tm[0].length;
    var el = new Element(doc, tag), selfClose = false;
    var ar = /\s*([^\s"'>\/=]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?|\s*(\/?)>/g;
    for (;;) {
      ar.lastIndex = i; var a = ar.exec(html);
      if (!a || a.index !== i) { var g = html.indexOf('>', i); i = g < 0 ? L : g + 1; break; }
      i = ar.lastIndex;
      if (a[0].indexOf('>') >= 0 && a[1] === undefined) { selfClose = a[5] === '/'; break; }
      if (a[1] === '/') continue;
      var k2 = a[1].toLowerCase(); if (!el._a.hasOwnProperty(k2)) el._a[k2] = decode(a[2] != null ? a[2] : a[3] != null ? a[3] : a[4] != null ? a[4] : '');
    }
    var ic = IMPLIED_CLOSE[tag];
    if (ic) { for (var k3 = stack.length - 1; k3 > 0; k3--) { var t3 = stack[k3].localName; if (ic[t3] && t3 === tag || (tag === 'td' || tag === 'th') && (t3 === 'td' || t3 === 'th') || tag === 'tr' && t3 === 'tr') { stack.length = k3; break; } if (t3 === 'table' || t3 === 'ul' || t3 === 'ol' || t3 === 'div') break; } }
    if (tag === 'p' || IMPLIED_CLOSE.p[tag]) { if (top().localName === 'p') stack.pop(); }
    top().appendChild(el);
    if (VOID[tag] || selfClose) continue;
    if (RAW[tag]) {
      var close = html.toLowerCase().indexOf('</' + tag, i); if (close < 0) close = L;
      var raw = html.slice(i, close); el.appendChild(new Text(doc, tag === 'textarea' || tag === 'title' ? decode(raw) : raw));
      var gt = html.indexOf('>', close); i = gt < 0 ? L : gt + 1; continue;
    }
    stack.push(el);
  }
}
function serialize(n, parentTag) {
  if (n.nodeType === 3) return RAW[parentTag] && parentTag !== 'textarea' && parentTag !== 'title' ? n.data : escText(n.data);
  if (n.nodeType === 8) return '<!--' + n.data + '-->';
  var s = '', i;
  if (n.nodeType === 1) {
    if (n._st) n._a.style = n._st._css();
    s = '<' + n.localName; for (var k in n._a) s += ' ' + k + (n._a[k] === '' ? '' : '="' + escAttr(n._a[k]) + '"'); s += '>';
    if (VOID[n.localName]) return s;
  }
  for (i = 0; i < n.childNodes.length; i++) s += serialize(n.childNodes[i], n.localName);
  if (n.nodeType === 1) s += '</' + n.localName + '>';
  return s;
}

/* ---------------- URL ---------------- */
function resolveURL(u, base) {
  u = String(u).trim(); if (/^[a-z][a-z0-9+.-]*:/i.test(u)) return u;
  var m = /^([a-z]+:)\/\/([^\/?#]*)([^?#]*)/i.exec(base || ''); if (!m) return u;
  if (u.slice(0, 2) === '//') return m[1] + u;
  if (u[0] === '/') return m[1] + '//' + m[2] + u;
  if (u[0] === '?' || u[0] === '#') return base.replace(/[?#].*$/, '') + u;
  var dir = m[3].replace(/[^\/]*$/, '') || '/', p = (dir + u).split('/'), out = [];
  for (var i = 0; i < p.length; i++) { if (p[i] === '..') { if (out.length > 1) out.pop(); } else if (p[i] !== '.') out.push(p[i]); }
  return m[1] + '//' + m[2] + out.join('/');
}
function Location(href) { this.href = href; var m = /^([a-z]+:)\/\/([^\/:?#]*)(?::(\d+))?([^?#]*)(\?[^#]*)?(#.*)?$/i.exec(href) || [];
  this.protocol = m[1] || ''; this.hostname = m[2] || ''; this.port = m[3] || ''; this.host = this.hostname + (this.port ? ':' + this.port : '');
  this.pathname = m[4] || '/'; this.search = m[5] || ''; this.hash = m[6] || ''; this.origin = this.protocol + '//' + this.host; }
Location.prototype.toString = function () { return this.href; };
Location.prototype.assign = Location.prototype.replace = function (u) { host.log('[navigazione richiesta] ' + resolveURL(u, this.href)); G.__nzNavigate = resolveURL(u, this.href); };
Location.prototype.reload = function () {};
function URLlite(u, base) { var h = resolveURL(u, base ? String(base) : undefined); var l = new Location(h); for (var k in l) if (typeof l[k] === 'string') this[k] = l[k];
  var sp = {}; (this.search.slice(1)).split('&').forEach(function (kv) { if (!kv) return; var i = kv.indexOf('='); sp[decodeURIComponent(i < 0 ? kv : kv.slice(0, i))] = i < 0 ? '' : decodeURIComponent(kv.slice(i + 1).replace(/\+/g, ' ')); });
  this.searchParams = { get: function (k) { return sp.hasOwnProperty(k) ? sp[k] : null; }, has: function (k) { return sp.hasOwnProperty(k); } }; }
URLlite.prototype.toString = function () { return this.href; };

/* ---------------- documento ---------------- */
function Document(url) { initNode(this, 9, '#document', this); this.URL = url; this._loaded = false; this.readyState = 'loading'; this._cookie = ''; }
var DP = Document.prototype = Object.create(NP); DP.constructor = Document;
DP.createElement = function (t) { return new Element(this, String(t)); };
DP.createElementNS = function (ns, t) { return new Element(this, String(t)); };
DP.createTextNode = function (s) { return new Text(this, String(s)); };
DP.createComment = function (s) { return new Comment(this, String(s)); };
DP.createDocumentFragment = function () { return new DocumentFragment(this); };
DP.createEvent = function () { return new Event(''); };
DP.getElementById = function (id) { id = String(id); return walk(this, function (n) { return n._a.id === id; }); };
DP.getElementsByName = function (nm) { return collect(this, function (n) { return n._a.name === nm; }); };
Object.defineProperties(DP, {
  documentElement: { get: function () { return this.children[0] || null; } },
  head: { get: function () { return this.querySelector('head'); } },
  body: { get: function () { return this.querySelector('body'); } },
  title: { get: function () { var t = this.querySelector('title'); return t ? t.textContent.trim() : ''; },
           set: function (v) { var t = this.querySelector('title'); if (!t) { t = this.createElement('title'); this.head.appendChild(t); } t.textContent = v; } },
  cookie: { get: function () { return this._cookie; }, set: function (v) { var kv = String(v).split(';')[0]; this._cookie = this._cookie ? this._cookie + '; ' + kv : kv; } },
  location: { get: function () { return G.location; } },
  defaultView: { get: function () { return G; } },
  currentScript: { get: function () { return this._cur || null; } },
  forms: { get: function () { return this.getElementsByTagName('form'); } },
  links: { get: function () { return this.querySelectorAll('a[href]'); } },
  images: { get: function () { return this.getElementsByTagName('img'); } },
  scripts: { get: function () { return this.getElementsByTagName('script'); } }
});
DP.write = function () {
  var html = Array.prototype.join.call(arguments, ''), s = this._cur;
  var f = this.createDocumentFragment(); parseInto(this, html, f);
  if (s && s.parentNode) s.parentNode.insertBefore(f, s.nextSibling); else (this.body || this.documentElement || this).appendChild(f);
};
DP.writeln = function () { this.write(Array.prototype.join.call(arguments, '') + '\n'); };
DP.open = DP.close = function () {};
DP.hasFocus = function () { return true; };

/* ---------------- eventi ---------------- */
function Event(t, o) { this.type = t; this.bubbles = !!(o && o.bubbles); this.cancelable = !!(o && o.cancelable); this.defaultPrevented = false; this.target = null; this.timeStamp = Date.now(); }
Event.prototype.preventDefault = function () { this.defaultPrevented = true; };
Event.prototype.stopPropagation = Event.prototype.stopImmediatePropagation = function () { this._stop = true; };
Event.prototype.initEvent = function (t, b, c) { this.type = t; this.bubbles = !!b; this.cancelable = !!c; };
function CustomEvent(t, o) { Event.call(this, t, o); this.detail = o && o.detail; }
CustomEvent.prototype = Object.create(Event.prototype);

/* ---------------- timer (tempo virtuale: niente attese reali) ---------------- */
var timers = [], timerSeq = 0, vnow = 0, timerRuns = 0;
function addTimer(f, ms, args, rep) { if (typeof f !== 'function') { var code = String(f); f = function () { (0, eval)(code); }; }
  ms = Math.max(0, +ms || 0); var id = ++timerSeq; timers.push({ id: id, f: f, at: vnow + ms, ms: ms, args: args, rep: rep }); return id; }
function clearTimer(id) { for (var i = 0; i < timers.length; i++) if (timers[i].id === id) { timers.splice(i, 1); return; } }
/* esegue il prossimo timer; ritorna false se non ce ne sono o se si è superato il tetto */
G.__nzTick = function (maxVirtualMs, maxRuns) {
  if (!timers.length || timerRuns >= maxRuns) return false;
  var bi = 0; for (var i = 1; i < timers.length; i++) if (timers[i].at < timers[bi].at) bi = i;
  var t = timers[bi]; if (t.at > maxVirtualMs) return false;
  vnow = Math.max(vnow, t.at); timerRuns++;
  if (t.rep) t.at = vnow + Math.max(t.ms, 10); else timers.splice(bi, 1);
  try { t.f.apply(G, t.args); } catch (e) { reportError(e); }
  return true;
};

/* ---------------- rete: fetch / XMLHttpRequest sopra __nz.fetch (sincrono nell'host) ---------------- */
function Response(body, url, status) { this.ok = status >= 200 && status < 300; this.status = status; this.url = url; this._b = body; this.headers = { get: function () { return null; } }; }
Response.prototype.text = function () { return Promise.resolve(this._b); };
Response.prototype.json = function () { var b = this._b; return new Promise(function (ok) { ok(JSON.parse(b)); }); };
G.fetch = function (u, o) {
  var url = resolveURL(typeof u === 'object' ? u.url : u, G.__nzDoc.URL);
  return new Promise(function (ok, ko) {
    setTimeout(function () { var b = host.fetch(url, (o && o.method) || 'GET'); if (b == null) ko(new TypeError('Failed to fetch ' + url)); else ok(new Response(b, url, 200)); }, 0);
  });
};
function XMLHttpRequest() { this.readyState = 0; this.status = 0; this.responseText = ''; this.response = ''; this._ls = null; this.responseType = ''; }
XMLHttpRequest.prototype = Object.create(NP);
XMLHttpRequest.prototype.open = function (m, u) { this._m = m; this._u = resolveURL(u, G.__nzDoc.URL); this.readyState = 1; };
XMLHttpRequest.prototype.setRequestHeader = function () {};
XMLHttpRequest.prototype.getResponseHeader = function () { return null; };
XMLHttpRequest.prototype.getAllResponseHeaders = function () { return ''; };
XMLHttpRequest.prototype.abort = function () { this._ab = true; };
XMLHttpRequest.prototype.send = function () {
  var x = this; setTimeout(function () { if (x._ab) return; var b = host.fetch(x._u, x._m);
    x.readyState = 4; x.status = b == null ? 0 : 200; x.responseText = b || '';
    x.response = x.responseType === 'json' ? (b ? JSON.parse(b) : null) : x.responseText;
    x.dispatchEvent(new Event('readystatechange')); x.dispatchEvent(new Event(b == null ? 'error' : 'load')); x.dispatchEvent(new Event('loadend')); }, 0);
};
XMLHttpRequest.DONE = 4;

/* ---------------- window ---------------- */
function reportError(e) { host.log('[errore script] ' + (e && e.stack ? e + '\n' + e.stack : e)); }
var store = {};
var storage = { getItem: function (k) { return store.hasOwnProperty(k) ? store[k] : null; }, setItem: function (k, v) { store[k] = String(v); }, removeItem: function (k) { delete store[k]; }, clear: function () { store = {}; }, key: function (i) { return Object.keys(store)[i] || null; }, get length() { return Object.keys(store).length; } };
var W = {
  window: G, self: G, top: G, parent: G, globalThis: G,
  Node: Node, Element: Element, HTMLElement: HTMLElement, Text: Text, Comment: Comment, Document: Document, DocumentFragment: DocumentFragment,
  Event: Event, CustomEvent: CustomEvent, XMLHttpRequest: XMLHttpRequest, URL: URLlite,
  setTimeout: function (f, ms) { return addTimer(f, ms, Array.prototype.slice.call(arguments, 2), false); },
  setInterval: function (f, ms) { return addTimer(f, ms, Array.prototype.slice.call(arguments, 2), true); },
  clearTimeout: clearTimer, clearInterval: clearTimer,
  requestAnimationFrame: function (f) { return addTimer(function () { f(vnow); }, 16, [], false); }, cancelAnimationFrame: clearTimer,
  queueMicrotask: function (f) { Promise.resolve().then(f); },
  navigator: { userAgent: 'Mozilla/5.0 (Windows 98; Win9x 4.90) NotZilla/0.5', language: 'it-IT', languages: ['it-IT', 'it'], platform: 'Win32', cookieEnabled: true, onLine: true },
  screen: { width: 800, height: 600, availWidth: 800, availHeight: 572, colorDepth: 8 },
  innerWidth: 800, innerHeight: 600, devicePixelRatio: 1, pageXOffset: 0, pageYOffset: 0, scrollX: 0, scrollY: 0,
  scrollTo: function () {}, scrollBy: function () {}, alert: function (m) { host.log('[alert] ' + m); }, confirm: function () { return false; }, prompt: function () { return null; },
  open: function (u) { host.log('[window.open] ' + u); return null; }, print: function () {}, focus: function () {},
  getComputedStyle: function (el) { return el.style; },
  matchMedia: function (q) { return { matches: false, media: q, addListener: function () {}, removeListener: function () {}, addEventListener: function () {}, removeEventListener: function () {} }; },
  localStorage: storage, sessionStorage: storage,
  history: { length: 1, state: null, pushState: function (s, t, u) { if (u) G.location = new Location(resolveURL(u, G.location.href)); }, replaceState: function (s, t, u) { if (u) G.location = new Location(resolveURL(u, G.location.href)); }, back: function () {}, forward: function () {}, go: function () {} },
  console: { log: function () { host.log(Array.prototype.join.call(arguments, ' ')); } },
  atob: function (s) { var c = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/', o = '', b = 0, n = 0; s = String(s).replace(/[^A-Za-z0-9+\/]/g, '');
    for (var i = 0; i < s.length; i++) { b = (b << 6) | c.indexOf(s[i]); n += 6; if (n >= 8) { n -= 8; o += String.fromCharCode((b >> n) & 255); } } return o; },
  btoa: function (s) { var c = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/', o = ''; s = String(s);
    for (var i = 0; i < s.length; i += 3) { var a = s.charCodeAt(i), b = s.charCodeAt(i + 1), d = s.charCodeAt(i + 2), t = (a << 16) | ((b || 0) << 8) | (d || 0);
      o += c[t >> 18 & 63] + c[t >> 12 & 63] + (i + 1 < s.length ? c[t >> 6 & 63] : '=') + (i + 2 < s.length ? c[t & 63] : '='); } return o; },
  MutationObserver: function () { this.observe = this.disconnect = function () {}; this.takeRecords = function () { return []; }; },
  IntersectionObserver: function () { this.observe = this.unobserve = this.disconnect = function () {}; },
  ResizeObserver: function () { this.observe = this.unobserve = this.disconnect = function () {}; }
};
W.console.warn = W.console.error = W.console.info = W.console.debug = W.console.log;
for (var k in W) G[k] = W[k];
G.addEventListener = NP.addEventListener; G.removeEventListener = NP.removeEventListener;
G.dispatchEvent = function (ev) { ev.target = ev.target || G; var l = G._ls && G._ls[ev.type]; if (l) l.slice().forEach(function (x) { try { x.f.call(G, ev); } catch (e) { reportError(e); } });
  var h = G['on' + ev.type]; if (typeof h === 'function') try { h.call(G, ev); } catch (e) { reportError(e); } return true; };

/* ---------------- caricamento pagina ---------------- */
function runScript(doc, s) {
  var type = (s.getAttribute('type') || '').toLowerCase();
  if (type && !/^(text|application)\/(javascript|ecmascript|x-javascript)$|^module$/.test(type)) return;
  if (type === 'module') { host.log('[script module saltato] ' + (s.getAttribute('src') || 'inline')); return; }
  var code, name;
  if (s.hasAttribute('src')) { name = s.src; code = host.fetch(name, 'GET'); if (code == null) { host.log('[script non scaricato] ' + name); return; } }
  else { code = s.textContent; name = doc.URL + '#inline'; }
  doc._cur = s;
  try { host.evalScript(code, name); } catch (e) { reportError(e); }
  doc._cur = null;
  if (s.hasAttribute('src')) s.dispatchEvent(new Event('load'));
}
Document.prototype._runDynScript = function (s) { var d = this; setTimeout(function () { runScript(d, s); }, 0); };
G.__nzLoad = function (html, url) {
  var doc = new Document(url); G.__nzDoc = doc; G.document = doc; G.location = new Location(url);
  parseInto(doc, html, doc);
  /* normalizza: un solo <html> con <head> e <body> */
  if (!doc.documentElement || doc.documentElement.localName !== 'html') { var h = doc.createElement('html'); var kids = doc.childNodes.slice(); for (var i = 0; i < kids.length; i++) h.appendChild(kids[i]); doc.appendChild(h); }
  var root = doc.documentElement;
  if (!doc.head) root.insertBefore(doc.createElement('head'), root.firstChild);
  if (!doc.body) root.appendChild(doc.createElement('body'));
  var scripts = doc.getElementsByTagName('script'), deferred = [];
  for (var j = 0; j < scripts.length; j++) { var s = scripts[j]; if (s.hasAttribute('defer') || s.hasAttribute('async')) deferred.push(s); else runScript(doc, s); }
  for (j = 0; j < deferred.length; j++) runScript(doc, deferred[j]);
  doc._loaded = true; doc.readyState = 'interactive';
  doc.dispatchEvent(new Event('DOMContentLoaded', { bubbles: true }));
  doc.readyState = 'complete';
  G.dispatchEvent(new Event('load'));
  var all = doc.getElementsByTagName('*'); for (j = 0; j < all.length; j++) if (all[j].localName === 'body' && all[j]._a.onload) { try { (0, eval)(all[j]._a.onload); } catch (e) { reportError(e); } }
};
G.__nzSnapshot = function () { var d = G.__nzDoc, s = ''; for (var i = 0; i < d.childNodes.length; i++) s += serialize(d.childNodes[i], ''); return '<!DOCTYPE html>\n' + s; };
})(globalThis);
