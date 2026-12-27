// The page's DOM, events and task loop for its scripts (#167,
// kernel/docs/browser-js.md). js_dom.c evaluates this once per page, before
// the page's scripts, and keeps the object it returns; the page never sees it.
//
// The scripts' tree lives here, in JavaScript. The renderer hands the parsed
// document over as records, and after every task that changed the tree takes
// it back flattened the same way (js_dom.h), restyles and repaints it. Node
// n of the renderer's DOM is flat[n] here, until the next flatten.
//
// A record: fields joined by \x1f, records by \x1e:
//   depth (1: a child of the document), tag ("#text"), text,
//   then href src alt title id class style value type name placeholder,
//   each "" when absent or "=" + its value.
(function (now, limits) {
  'use strict';
  const g = globalThis;
  const FIELDS = ['href', 'src', 'alt', 'title', 'id', 'class', 'style', 'value', 'type', 'name', 'placeholder'];
  // The elements the renderer draws; others keep their children, unseen themselves
  const KNOWN = new Set(['head', 'body', 'title', 'h1', 'h2', 'h3', 'h4', 'h5', 'h6', 'p', 'div', 'section',
    'ul', 'ol', 'li', 'a', 'img', 'br', 'em', 'strong', 'span', 'pre', 'code', 'form', 'input', 'button', 'label']);
  const VOID = new Set(['img', 'br', 'input', 'hr', 'meta', 'link']);
  const CONTROL = /[\x00-\x08\x0b\x0c\x0e-\x1f]/g;
  // What the renderer's side relies on, taken before any of the page's
  // scripts can replace it: a page that breaks the built-ins only breaks its
  // own scripts, never the tree that reaches the screen
  const apply = Reflect.apply;
  const uncurry = f => (self, ...args) => apply(f, self, args);
  const charCode = uncurry(String.prototype.charCodeAt);
  const slice = uncurry(String.prototype.slice);
  const setHas = uncurry(Set.prototype.has);
  const mapGet = uncurry(Map.prototype.get);
  const mapHas = uncurry(Map.prototype.has);
  const mapEach = uncurry(Map.prototype.forEach);
  const mapSet = uncurry(Map.prototype.set);
  const mapDelete = uncurry(Map.prototype.delete);
  const toNumber = Number;
  const larger = (a, b) => (a > b ? a : b);
  // Control characters (never a separator) as spaces
  function clean(s) {
    let out = null, from = 0;
    for (let i = 0; i < s.length; ++i) {
      const c = charCode(s, i);
      if (c < 0x20 && c !== 9 && c !== 10 && c !== 13) {
        out = (out === null ? '' : out) + slice(s, from, i) + ' ';
        from = i + 1;
      }
    }
    return out === null ? s : out + slice(s, from);
  }

  let dirty = true;          // the tree changed since the renderer last took it
  let flattened = false;     // this task flattened it: the renderer's node numbers changed
  let flat = [];             // node n of the renderer's DOM
  let focused = null;        // the element the renderer has focused (links, controls)
  let focusWanted = null;    // element.focus() asked for this one
  let navigation = null;     // location.href = ... asked for this address
  let firstError = '';       // a listener's or timer's uncaught error, for the status line
  let viewport = [0, 0];
  const changed = () => { dirty = true; };

  // --- errors: one listener's never stops the others ----------------------
  function report(e) {
    if (firstError) return;
    let text;
    try {
      text = e instanceof Error ? e.name + ': ' + e.message : 'uncaught ' + String(e);
      const at = e instanceof Error && typeof e.stack === 'string' ? /\(([^():]+):(\d+)/.exec(e.stack) : null;
      if (at) text += ' (' + at[1] + ', line ' + at[2] + ')';
    } catch (_) { text = 'an exception that cannot be shown'; }
    firstError = text.replace(/[\r\n]/g, ' ').slice(0, 120);
  }
  function call(fn, self, args) {
    try { return fn.apply(self, args); } catch (e) { report(e); return undefined; }
  }

  // --- events --------------------------------------------------------------
  const listeners = new WeakMap();
  class Event {
    constructor(type, init) {
      init = init || {};
      this.type = String(type);
      this.bubbles = !!init.bubbles;
      this.cancelable = !!init.cancelable;
      this.composed = !!init.composed;
      this.defaultPrevented = false;
      this.target = null;
      this.currentTarget = null;
      this.eventPhase = 0;
      this.isTrusted = false;
      this.timeStamp = now();
      this._stop = false;
      this._stopNow = false;
    }
    preventDefault() { if (this.cancelable) this.defaultPrevented = true; }
    stopPropagation() { this._stop = true; }
    stopImmediatePropagation() { this._stop = this._stopNow = true; }
    get srcElement() { return this.target; }
    get returnValue() { return !this.defaultPrevented; }
    set returnValue(v) { if (!v) this.preventDefault(); }
    composedPath() { return path(this.target); }
  }
  Event.NONE = 0; Event.CAPTURING_PHASE = 1; Event.AT_TARGET = 2; Event.BUBBLING_PHASE = 3;
  class CustomEvent extends Event {
    constructor(type, init) { super(type, init); this.detail = init && 'detail' in init ? init.detail : null; }
  }
  class UIEvent extends Event {
    constructor(type, init) { super(type, init); this.view = g; this.detail = (init && init.detail) || 0; }
  }
  class MouseEvent extends UIEvent {
    constructor(type, init) {
      super(type, init);
      init = init || {};
      this.clientX = this.pageX = this.x = init.clientX | 0;
      this.clientY = this.pageY = this.y = init.clientY | 0;
      this.button = init.button | 0;
      this.buttons = init.buttons | 0;
      this.shiftKey = !!init.shiftKey; this.ctrlKey = !!init.ctrlKey;
      this.altKey = !!init.altKey; this.metaKey = !!init.metaKey;
    }
  }
  class KeyboardEvent extends UIEvent {
    constructor(type, init) {
      super(type, init);
      init = init || {};
      this.key = init.key === undefined ? '' : String(init.key);
      this.code = init.code === undefined ? '' : String(init.code);
      this.keyCode = this.which = init.keyCode | 0;
      this.repeat = !!init.repeat;
      this.shiftKey = !!init.shiftKey; this.ctrlKey = !!init.ctrlKey;
      this.altKey = !!init.altKey; this.metaKey = !!init.metaKey;
    }
  }
  class InputEvent extends UIEvent {
    constructor(type, init) {
      super(type, init);
      this.data = init && init.data !== undefined ? init.data : null;
      this.inputType = (init && init.inputType) || '';
    }
  }
  class SubmitEvent extends Event {
    constructor(type, init) { super(type, init); this.submitter = (init && init.submitter) || null; }
  }
  class FocusEvent extends UIEvent {
    constructor(type, init) { super(type, init); this.relatedTarget = (init && init.relatedTarget) || null; }
  }

  class EventTarget {
    addEventListener(type, fn, options) {
      if (typeof fn !== 'function' && !(fn && typeof fn.handleEvent === 'function')) return;
      const capture = typeof options === 'boolean' ? options : !!(options && options.capture);
      const once = !!(options && typeof options === 'object' && options.once);
      let map = listeners.get(this);
      if (!map) listeners.set(this, map = new Map());
      let list = map.get(type);
      if (!list) map.set(type, list = []);
      if (!list.some(l => l.fn === fn && l.capture === capture)) list.push({ fn, capture, once, removed: false });
    }
    removeEventListener(type, fn, options) {
      const capture = typeof options === 'boolean' ? options : !!(options && options.capture);
      const list = listeners.has(this) && listeners.get(this).get(type);
      if (!list) return;
      const i = list.findIndex(l => l.fn === fn && l.capture === capture);
      if (i >= 0) { list[i].removed = true; list.splice(i, 1); }
    }
    dispatchEvent(event) {
      if (!(event instanceof Event)) throw new TypeError('dispatchEvent needs an Event');
      dispatch(this, event);
      return !event.defaultPrevented;
    }
  }
  function path(target) {
    const p = [];
    for (let n = target; n; n = n.parentNode) p.push(n);
    if (p.length && p[p.length - 1] === document && target !== g) p.push(g);
    return p;
  }
  function invoke(node, event, capturing) {
    const map = listeners.get(node);
    const list = map && map.get(event.type);
    event.currentTarget = node;
    if (list && list.length) {
      for (const l of list.slice()) {
        if (l.removed || (event.eventPhase === 1 && !l.capture) || (event.eventPhase === 3 && l.capture)) continue;
        if (l.once) node.removeEventListener(event.type, l.fn, l.capture);
        if (typeof l.fn === 'function') call(l.fn, node, [event]);
        else call(l.fn.handleEvent, l.fn, [event]);
        if (event._stopNow) return;
      }
    }
    // on<type> handlers: in the bubbling phase, and at the target
    if (!capturing) {
      const handler = handlers.has(node) && handlers.get(node)['on' + event.type];
      if (typeof handler === 'function' && call(handler, node, [event]) === false) event.preventDefault();
    }
  }
  function dispatch(target, event) {
    const p = path(target);
    event.target = target;
    for (let i = p.length - 1; i > 0 && !event._stop; --i) { event.eventPhase = 1; invoke(p[i], event, true); }
    if (!event._stop) { event.eventPhase = 2; invoke(target, event, false); }
    if (event.bubbles)
      for (let i = 1; i < p.length && !event._stop; ++i) { event.eventPhase = 3; invoke(p[i], event, false); }
    event.eventPhase = 0;
    event.currentTarget = null;
    return !event.defaultPrevented;
  }
  const handlers = new WeakMap();
  function handlerProperty(proto, name) {
    Object.defineProperty(proto, name, {
      configurable: true,
      get() { return (handlers.has(this) && handlers.get(this)[name]) || null; },
      set(fn) {
        let h = handlers.get(this);
        if (!h) handlers.set(this, h = {});
        h[name] = typeof fn === 'function' ? fn : null;
      },
    });
  }
  for (const t of ['click', 'dblclick', 'mousedown', 'mouseup', 'keydown', 'keyup', 'keypress', 'input', 'change',
                   'submit', 'reset', 'focus', 'blur', 'load', 'error'])
    handlerProperty(EventTarget.prototype, 'on' + t);

  // --- nodes ---------------------------------------------------------------
  class Node extends EventTarget {
    constructor() {
      super();
      this.parentNode = null;
      this._kids = [];
    }
    get ownerDocument() { return this === document ? null : document; }
    get childNodes() { return this._kids.slice(); }
    get firstChild() { return this._kids[0] || null; }
    get lastChild() { return this._kids[this._kids.length - 1] || null; }
    get parentElement() { return this.parentNode instanceof Element ? this.parentNode : null; }
    get nextSibling() { return sibling(this, 1); }
    get previousSibling() { return sibling(this, -1); }
    get isConnected() { let n = this; while (n.parentNode) n = n.parentNode; return n === document; }
    hasChildNodes() { return this._kids.length > 0; }
    contains(other) { for (let n = other; n; n = n.parentNode) if (n === this) return true; return false; }
    appendChild(child) { return this.insertBefore(child, null); }
    insertBefore(child, ref) {
      if (!(child instanceof Node)) throw new TypeError('insertBefore needs a Node');
      if (child.contains(this)) throw new DOMException('the new child contains the parent', 'HierarchyRequestError');
      if (ref && ref.parentNode !== this) throw new DOMException('the reference is not a child', 'NotFoundError');
      if (child instanceof DocumentFragment) {
        for (const k of child.childNodes) this.insertBefore(k, ref);
        return child;
      }
      if (child === ref) return child;
      if (child.parentNode) child.parentNode.removeChild(child);
      const at = ref ? this._kids.indexOf(ref) : this._kids.length;
      this._kids.splice(at, 0, child);
      child.parentNode = this;
      changed();
      return child;
    }
    removeChild(child) {
      const i = this._kids.indexOf(child);
      if (i < 0) throw new DOMException('not a child of this node', 'NotFoundError');
      this._kids.splice(i, 1);
      child.parentNode = null;
      if (focused && child.contains(focused)) focused = null;
      changed();
      return child;
    }
    replaceChild(child, old) { this.insertBefore(child, old); return this.removeChild(old); }
    remove() { if (this.parentNode) this.parentNode.removeChild(this); }
    get textContent() {
      let s = '';
      const walk = n => { for (const k of n._kids) k instanceof Text ? (s += k.data) : walk(k); };
      walk(this);
      return s;
    }
    set textContent(v) {
      for (const k of this._kids) k.parentNode = null;
      this._kids = [];
      const s = v === null || v === undefined ? '' : String(v);
      if (s) this.appendChild(new Text(s));
      changed();
    }
    get nodeValue() { return null; }
    append(...nodes) { for (const n of nodes) this.appendChild(n instanceof Node ? n : new Text(String(n))); }
    prepend(...nodes) {
      const first = this.firstChild;
      for (const n of nodes) this.insertBefore(n instanceof Node ? n : new Text(String(n)), first);
    }
    replaceChildren(...nodes) { this.textContent = ''; this.append(...nodes); }
    cloneNode(deep) {
      const copy = this._shallow();
      if (deep) for (const k of this._kids) copy.appendChild(k.cloneNode(true));
      return copy;
    }
    isEqualNode(other) { return !!other && serialize(this) === serialize(other); }
  }
  Node.ELEMENT_NODE = 1; Node.TEXT_NODE = 3; Node.DOCUMENT_NODE = 9; Node.DOCUMENT_FRAGMENT_NODE = 11;
  function sibling(node, step) {
    const p = node.parentNode;
    if (!p) return null;
    return p._kids[p._kids.indexOf(node) + step] || null;
  }

  class Text extends Node {
    constructor(data) { super(); this._data = data === undefined ? '' : String(data); }
    get nodeType() { return 3; }
    get nodeName() { return '#text'; }
    get data() { return this._data; }
    set data(v) { this._data = String(v); changed(); }
    get nodeValue() { return this._data; }
    set nodeValue(v) { this.data = v; }
    get textContent() { return this._data; }
    set textContent(v) { this.data = v === null || v === undefined ? '' : v; }
    get length() { return this._data.length; }
    get wholeText() { return this._data; }
    _shallow() { return new Text(this._data); }
  }
  class Comment extends Node {
    constructor(data) { super(); this.data = String(data === undefined ? '' : data); }
    get nodeType() { return 8; }
    get nodeName() { return '#comment'; }
    _shallow() { return new Comment(this.data); }
  }
  class DocumentFragment extends Node {
    get nodeType() { return 11; }
    get nodeName() { return '#document-fragment'; }
    get children() { return this._kids.filter(k => k instanceof Element); }
    querySelector(s) { return query(this, s, true)[0] || null; }
    querySelectorAll(s) { return query(this, s, false); }
    getElementById(id) { return query(this, '#' + cssEscape(id), true)[0] || null; }
    _shallow() { return new DocumentFragment(); }
  }

  class DOMException extends Error {
    constructor(message, name) { super(message); this.name = name || 'Error'; }
  }

  // --- elements ------------------------------------------------------------
  class DOMTokenList {
    constructor(el) { this._el = el; }
    _list() { return (this._el.getAttribute('class') || '').split(/\s+/).filter(Boolean); }
    _set(list) { this._el.setAttribute('class', list.join(' ')); }
    get length() { return this._list().length; }
    get value() { return this._el.getAttribute('class') || ''; }
    item(i) { return this._list()[i] || null; }
    contains(t) { return this._list().includes(String(t)); }
    add(...tokens) {
      const list = this._list();
      for (const t of tokens.map(String)) { check(t); if (!list.includes(t)) list.push(t); }
      this._set(list);
    }
    remove(...tokens) {
      const drop = tokens.map(String);
      drop.forEach(check);
      this._set(this._list().filter(t => !drop.includes(t)));
    }
    toggle(t, force) {
      t = String(t);
      check(t);
      const has = this.contains(t);
      const want = force === undefined ? !has : !!force;
      if (want && !has) this.add(t);
      if (!want && has) this.remove(t);
      return want;
    }
    replace(a, b) {
      const list = this._list();
      const i = list.indexOf(String(a));
      if (i < 0) return false;
      list[i] = String(b);
      this._set(list.filter((t, k) => list.indexOf(t) === k));
      return true;
    }
    forEach(fn, self) { this._list().forEach((t, i) => fn.call(self, t, i, this)); }
    [Symbol.iterator]() { return this._list()[Symbol.iterator](); }
    toString() { return this.value; }
  }
  function check(t) {
    if (!t) throw new DOMException('an empty token', 'SyntaxError');
    if (/\s/.test(t)) throw new DOMException('a token with a space', 'InvalidCharacterError');
  }

  // element.style: the style attribute, a property at a time
  const STYLE = ['color', 'background-color', 'font-size', 'font-weight', 'font-family', 'margin', 'padding',
                 'border-width', 'border-color', 'display', 'background', 'border', 'width', 'height',
                 'text-align', 'visibility', 'opacity', 'text-decoration', 'cursor'];
  const camel = s => s.replace(/-([a-z])/g, (_, c) => c.toUpperCase());
  function parseStyle(text) {
    const map = new Map();
    for (const part of String(text || '').split(';')) {
      const i = part.indexOf(':');
      if (i > 0) map.set(part.slice(0, i).trim().toLowerCase(), part.slice(i + 1).trim());
    }
    return map;
  }
  class CSSStyleDeclaration {
    constructor(el) { this._el = el; }
    _map() { return parseStyle(this._el.getAttribute('style')); }
    _write(map) {
      const text = [...map].filter(([, v]) => v !== '').map(([k, v]) => k + ': ' + v).join('; ');
      if (text) this._el.setAttribute('style', text); else this._el.removeAttribute('style');
    }
    getPropertyValue(name) { return this._map().get(String(name).toLowerCase()) || ''; }
    setProperty(name, value) {
      const map = this._map();
      map.set(String(name).toLowerCase(), value === null || value === undefined ? '' : String(value));
      this._write(map);
    }
    removeProperty(name) {
      const map = this._map();
      const old = map.get(String(name).toLowerCase()) || '';
      map.delete(String(name).toLowerCase());
      this._write(map);
      return old;
    }
    get cssText() { return this._el.getAttribute('style') || ''; }
    set cssText(v) { this._el.setAttribute('style', String(v)); }
    get length() { return this._map().size; }
  }
  for (const p of STYLE)
    Object.defineProperty(CSSStyleDeclaration.prototype, camel(p), {
      get() { return this.getPropertyValue(p); },
      set(v) { this.setProperty(p, v); },
    });

  class Element extends Node {
    constructor(tag) {
      super();
      this._tag = String(tag).toLowerCase();
      this._attrs = new Map();
      this._value = undefined;           // an input's value, once edited or set
    }
    get nodeType() { return 1; }
    get nodeName() { return this._tag.toUpperCase(); }
    get tagName() { return this._tag.toUpperCase(); }
    get localName() { return this._tag; }
    getAttribute(n) { n = String(n).toLowerCase(); return this._attrs.has(n) ? this._attrs.get(n) : null; }
    setAttribute(n, v) {
      n = String(n).toLowerCase();
      if (!/^[^\s"'>\/=]+$/.test(n)) throw new DOMException('not an attribute name', 'InvalidCharacterError');
      this._attrs.set(n, String(v));
      changed();
    }
    removeAttribute(n) { if (this._attrs.delete(String(n).toLowerCase())) changed(); }
    hasAttribute(n) { return this._attrs.has(String(n).toLowerCase()); }
    toggleAttribute(n, force) {
      const want = force === undefined ? !this.hasAttribute(n) : !!force;
      if (want) this.setAttribute(n, this.getAttribute(n) || ''); else this.removeAttribute(n);
      return want;
    }
    getAttributeNames() { return [...this._attrs.keys()]; }
    get attributes() { return [...this._attrs].map(([name, value]) => ({ name, value })); }
    get id() { return this.getAttribute('id') || ''; }
    set id(v) { this.setAttribute('id', v); }
    get className() { return this.getAttribute('class') || ''; }
    set className(v) { this.setAttribute('class', v); }
    get classList() { return new DOMTokenList(this); }
    get style() { return new CSSStyleDeclaration(this); }
    get title() { return this.getAttribute('title') || ''; }
    set title(v) { this.setAttribute('title', v); }
    get hidden() { return this.hasAttribute('hidden'); }
    set hidden(v) { this.toggleAttribute('hidden', !!v); }
    get dataset() {
      const el = this;
      const key = k => 'data-' + String(k).replace(/[A-Z]/g, c => '-' + c.toLowerCase());
      return new Proxy({}, {
        get: (_, k) => typeof k === 'string' ? (el.getAttribute(key(k)) ?? undefined) : undefined,
        set: (_, k, v) => { el.setAttribute(key(k), v); return true; },
        deleteProperty: (_, k) => { el.removeAttribute(key(k)); return true; },
        has: (_, k) => el.hasAttribute(key(k)),
        ownKeys: () => el.getAttributeNames().filter(n => n.startsWith('data-'))
          .map(n => camel(n.slice(5))),
        getOwnPropertyDescriptor: (_, k) => el.hasAttribute(key(k))
          ? { value: el.getAttribute(key(k)), enumerable: true, configurable: true, writable: true } : undefined,
      });
    }
    get children() { return this._kids.filter(k => k instanceof Element); }
    get childElementCount() { return this.children.length; }
    get firstElementChild() { return this.children[0] || null; }
    get lastElementChild() { const c = this.children; return c[c.length - 1] || null; }
    get nextElementSibling() { let n = this.nextSibling; while (n && !(n instanceof Element)) n = n.nextSibling; return n; }
    get previousElementSibling() {
      let n = this.previousSibling;
      while (n && !(n instanceof Element)) n = n.previousSibling;
      return n;
    }
    querySelector(s) { return query(this, s, true)[0] || null; }
    querySelectorAll(s) { return query(this, s, false); }
    getElementsByTagName(t) { return query(this, String(t), false); }
    getElementsByClassName(c) {
      return query(this, String(c).split(/\s+/).filter(Boolean).map(x => '.' + cssEscape(x)).join(''), false);
    }
    matches(s) { return parseSelector(s).some(sel => matches(this, sel)); }
    closest(s) {
      const list = parseSelector(s);
      for (let n = this; n instanceof Element; n = n.parentNode) if (list.some(sel => matches(n, sel))) return n;
      return null;
    }
    get innerHTML() { return this._kids.map(serialize).join(''); }
    set innerHTML(html) {
      this.textContent = '';
      parseHTML(String(html), this);
    }
    get outerHTML() { return serialize(this); }
    get innerText() { return this.textContent; }
    set innerText(v) { this.textContent = v; }
    insertAdjacentHTML(where, html) {
      const box = new DocumentFragment();
      parseHTML(String(html), box);
      insertAdjacent(this, where, box);
    }
    insertAdjacentElement(where, el) { insertAdjacent(this, where, el); return el; }
    insertAdjacentText(where, text) { insertAdjacent(this, where, new Text(text)); }
    before(...nodes) { for (const n of nodes) this.parentNode && this.parentNode.insertBefore(asNode(n), this); }
    after(...nodes) {
      const next = this.nextSibling;
      for (const n of nodes) this.parentNode && this.parentNode.insertBefore(asNode(n), next);
    }
    replaceWith(...nodes) { const p = this.parentNode; if (!p) return; this.before(...nodes); p.removeChild(this); }
    focus() { if (this.isConnected) focusWanted = this; }
    blur() { if (focused === this) focusWanted = document.body; }
    click() {
      const e = new MouseEvent('click', { bubbles: true, cancelable: true });
      if (dispatch(this, e)) activation(this, e);
    }
    getBoundingClientRect() { return { x: 0, y: 0, width: 0, height: 0, top: 0, left: 0, right: 0, bottom: 0 }; }
    scrollIntoView() {}
    // Links and controls
    get href() { return this.getAttribute('href') || ''; }
    set href(v) { this.setAttribute('href', v); }
    get src() { return this.getAttribute('src') || ''; }
    set src(v) { this.setAttribute('src', v); }
    get alt() { return this.getAttribute('alt') || ''; }
    set alt(v) { this.setAttribute('alt', v); }
    get name() { return this.getAttribute('name') || ''; }
    set name(v) { this.setAttribute('name', v); }
    get type() {
      const t = (this.getAttribute('type') || '').toLowerCase();
      if (this._tag === 'button') return t === 'button' || t === 'reset' ? t : 'submit';
      return this._tag === 'input' ? t || 'text' : t;
    }
    set type(v) { this.setAttribute('type', v); }
    get placeholder() { return this.getAttribute('placeholder') || ''; }
    set placeholder(v) { this.setAttribute('placeholder', v); }
    get value() {
      if (this._tag === 'input') return this._value !== undefined ? this._value : this.getAttribute('value') || '';
      if (this._tag === 'button') return this.getAttribute('value') || '';
      return undefined;
    }
    set value(v) {
      if (this._tag !== 'input' && this._tag !== 'button') return;
      if (this._tag === 'button') return this.setAttribute('value', v);
      this._value = v === null || v === undefined ? '' : String(v);
      changed();
    }
    get defaultValue() { return this.getAttribute('value') || ''; }
    set defaultValue(v) { this.setAttribute('value', v); }
    get disabled() { return this.hasAttribute('disabled'); }
    set disabled(v) { this.toggleAttribute('disabled', !!v); }
    get form() { return this.closest('form'); }
    get elements() { return this.querySelectorAll('input, button'); }
    submit() { submitForm(this, null, false); }
    requestSubmit(submitter) { submitForm(this, submitter || null, true); }
    reset() {
      for (const c of this.querySelectorAll('input')) c._value = undefined;
      changed();
    }
    _shallow() {
      const e = document.createElement(this._tag);
      for (const [k, v] of this._attrs) e._attrs.set(k, v);
      e._value = this._value;
      return e;
    }
  }
  for (const t of ['abort', 'scroll', 'mouseover', 'mouseout']) handlerProperty(Element.prototype, 'on' + t);
  const asNode = n => n instanceof Node ? n : new Text(String(n));
  function insertAdjacent(el, where, node) {
    switch (String(where).toLowerCase()) {
    case 'beforebegin': if (el.parentNode) el.parentNode.insertBefore(node, el); break;
    case 'afterbegin': el.insertBefore(node, el.firstChild); break;
    case 'beforeend': el.appendChild(node); break;
    case 'afterend': if (el.parentNode) el.parentNode.insertBefore(node, el.nextSibling); break;
    default: throw new DOMException('not a position', 'SyntaxError');
    }
  }

  // --- selectors: type, #id, .class, [attr], [attr=value], *, :not(), and
  // the descendant, child (>), next (+) and later (~) combinators ------------
  function cssEscape(s) { return String(s).replace(/[^\w-]/g, c => '\\' + c); }
  function parseSelector(text) {
    const s = String(text);
    const list = [];
    let i = 0;
    const fail = () => { throw new DOMException("'" + s + "' is not a valid selector", 'SyntaxError'); };
    const ident = () => {
      let out = '';
      while (i < s.length) {
        const c = s[i];
        if (c === '\\' && i + 1 < s.length) { out += s[i + 1]; i += 2; }
        else if (/[\w\-\u00a0-\uffff]/.test(c)) { out += c; ++i; }
        else break;
      }
      return out;
    };
    const ws = () => { while (i < s.length && /\s/.test(s[i])) ++i; };
    const compound = () => {
      const c = { tag: null, id: null, classes: [], attrs: [], not: [] };
      let any = false;
      if (s[i] === '*') { ++i; any = true; }
      else if (/[\w\-\\]/.test(s[i] || '')) { c.tag = ident().toLowerCase(); any = true; }
      for (;;) {
        const ch = s[i];
        if (ch === '#') { ++i; c.id = ident(); if (!c.id) fail(); }
        else if (ch === '.') { ++i; const k = ident(); if (!k) fail(); c.classes.push(k); }
        else if (ch === '[') {
          ++i; ws();
          const name = ident().toLowerCase();
          if (!name) fail();
          ws();
          let op = null, value = null;
          const m = /^([~|^$*]?=)/.exec(s.slice(i));
          if (m) {
            op = m[1]; i += op.length; ws();
            if (s[i] === '"' || s[i] === "'") {
              const q = s[i++];
              const end = s.indexOf(q, i);
              if (end < 0) fail();
              value = s.slice(i, end); i = end + 1;
            } else value = ident();
            ws();
          }
          if (s[i] !== ']') fail();
          ++i;
          c.attrs.push({ name, op, value });
        } else if (ch === ':') {
          ++i;
          const name = ident().toLowerCase();
          if (name === 'not' && s[i] === '(') {
            const end = s.indexOf(')', i);
            if (end < 0) fail();
            c.not.push(...parseSelector(s.slice(i + 1, end)));
            i = end + 1;
          } else if (name === 'first-child') c.attrs.push({ pseudo: 'first' });
          else if (name === 'last-child') c.attrs.push({ pseudo: 'last' });
          else if (name === 'focus') c.attrs.push({ pseudo: 'focus' });
          else if (name === 'checked' || name === 'disabled') c.attrs.push({ name, op: null, value: null });
          else fail();
        } else break;
        any = true;
      }
      if (!any) fail();
      return c;
    };
    for (;;) {
      ws();
      const steps = [{ c: compound(), comb: null }];
      for (;;) {
        const before = i;
        ws();
        if (i >= s.length || s[i] === ',') break;
        let comb = ' ';
        if ('>+~'.includes(s[i])) { comb = s[i++]; ws(); }
        else if (i === before) fail();
        steps.push({ c: compound(), comb });
      }
      list.push(steps);
      if (i >= s.length) break;
      ++i;
    }
    return list;
  }
  function one(el, c) {
    if (!(el instanceof Element)) return false;
    if (c.tag && el._tag !== c.tag) return false;
    if (c.id !== null && el.id !== c.id) return false;
    if (c.classes.length) {
      const have = el.className.split(/\s+/);
      if (!c.classes.every(k => have.includes(k))) return false;
    }
    for (const a of c.attrs) {
      if (a.pseudo === 'first') { if (el.previousElementSibling) return false; continue; }
      if (a.pseudo === 'last') { if (el.nextElementSibling) return false; continue; }
      if (a.pseudo === 'focus') { if (focused !== el) return false; continue; }
      const v = el.getAttribute(a.name);
      if (v === null) return false;
      if (!a.op) continue;
      const w = a.value;
      if (a.op === '=' && v !== w) return false;
      if (a.op === '~=' && !v.split(/\s+/).includes(w)) return false;
      if (a.op === '|=' && v !== w && !v.startsWith(w + '-')) return false;
      if (a.op === '^=' && !(w && v.startsWith(w))) return false;
      if (a.op === '$=' && !(w && v.endsWith(w))) return false;
      if (a.op === '*=' && !(w && v.includes(w))) return false;
    }
    if (c.not.length && c.not.some(sel => matches(el, sel))) return false;
    return true;
  }
  function matches(el, steps, k = steps.length - 1) {
    if (!one(el, steps[k].c)) return false;
    if (k === 0) return true;
    const comb = steps[k].comb;
    if (comb === '>') return matches(el.parentNode, steps, k - 1);
    if (comb === ' ') {
      for (let p = el.parentNode; p instanceof Element; p = p.parentNode) if (matches(p, steps, k - 1)) return true;
      return false;
    }
    if (comb === '+') return !!el.previousElementSibling && matches(el.previousElementSibling, steps, k - 1);
    for (let p = el.previousElementSibling; p; p = p.previousElementSibling) if (matches(p, steps, k - 1)) return true;
    return false;
  }
  function query(root, selector, first) {
    const list = parseSelector(selector);
    const out = [];
    const walk = n => {
      for (const k of n._kids) {
        if (k instanceof Element && list.some(sel => matches(k, sel))) {
          out.push(k);
          if (first) return true;
        }
        if (walk(k)) return true;
      }
      return false;
    };
    walk(root);
    return out;
  }

  // --- HTML for innerHTML: elements, attributes, text and the common entities
  const ENTITIES = { amp: '&', lt: '<', gt: '>', quot: '"', apos: "'", nbsp: '\u00a0' };
  const decodeEntities = s => s.replace(/&(#x[0-9a-f]+|#\d+|[a-z]+);/gi, (m, e) => {
    if (e[0] === '#') {
      const n = e[1] === 'x' || e[1] === 'X' ? parseInt(e.slice(2), 16) : parseInt(e.slice(1), 10);
      return n > 0 && n <= 0x10ffff && !(n >= 0xd800 && n <= 0xdfff) ? String.fromCodePoint(n) : '\ufffd';
    }
    return ENTITIES[e.toLowerCase()] ?? m;
  });
  // The fragment grammar is intentionally smaller than HTML5. Tokenize with
  // a forward-only cursor: a quoted value owns its '>' characters and even
  // an unterminated token is consumed once, not retried at every '<'.
  function parseHTML(html, into) {
    const stack = [into];
    const end = html.length;
    const space = c => /\s/.test(c);
    const letter = c => /[a-zA-Z]/.test(c);
    const tagChar = c => /[\w:-]/.test(c);
    const attrChar = c => !/[\s"'><\/=]/.test(c);
    let i = 0;
    const skipSpace = () => { while (i < end && space(html[i])) ++i; };
    while (i < end) {
      const top = stack[stack.length - 1];
      const start = i;
      const text = () => top.appendChild(new Text(decodeEntities(html.slice(start, i))));
      if (html[i] !== '<') {
        while (i < end && html[i] !== '<') ++i;
        text();
        continue;
      }
      if (html.startsWith('<!--', i)) {
        const close = html.indexOf('-->', i + 4);
        i = close < 0 ? end : close + 3;
        continue;
      }
      ++i;
      const closing = html[i] === '/';
      if (closing) ++i;
      if (i >= end || !letter(html[i])) { text(); continue; }

      const nameStart = i++;
      while (i < end && tagChar(html[i])) ++i;
      const tag = html.slice(nameStart, i).toLowerCase();
      const attrs = new Map();
      let selfClose = false, complete = false;
      // A tag/attribute name or value must be followed by whitespace or a
      // delimiter. A boolean attribute may already have consumed whitespace
      // while looking for an optional '='.
      let separated = false;
      while (i < end) {
        const beforeSpace = i;
        skipSpace();
        separated = separated || i !== beforeSpace;
        if (html[i] === '>') { ++i; complete = true; break; }
        if (html[i] === '/' && html[i + 1] === '>') {
          i += 2; selfClose = complete = true; break;
        }
        if (i >= end || !separated || !attrChar(html[i])) break;
        const attrStart = i++;
        while (i < end && attrChar(html[i])) ++i;
        const name = html.slice(attrStart, i).toLowerCase();
        const afterName = i;
        skipSpace();
        separated = i !== afterName;
        let value = '';
        if (html[i] === '=') {
          ++i;
          skipSpace();
          if (i >= end || html[i] === '>' || html[i] === '<') break;
          const quote = html[i];
          if (quote === '"' || quote === "'") {
            const valueStart = ++i;
            while (i < end && html[i] !== quote) ++i;
            if (i === end) break;
            value = html.slice(valueStart, i++);
          } else {
            const valueStart = i;
            // As in HTML, '/' belongs to an unquoted value unless it was
            // separated from that value by whitespace.
            while (i < end && !space(html[i]) && html[i] !== '>' && html[i] !== '<') ++i;
            value = html.slice(valueStart, i);
          }
          separated = false;
        }
        if (!closing) attrs.set(name, decodeEntities(value));
      }
      if (!complete) { text(); continue; }
      if (closing) {
        for (let k = stack.length - 1; k > 0; --k)
          if (stack[k]._tag === tag) { stack.length = k; break; }
        continue;
      }
      const el = document.createElement(tag);
      for (const [name, value] of attrs) el._attrs.set(name, value);
      top.appendChild(el);
      if (!selfClose && !VOID.has(tag) && stack.length < 64) stack.push(el);
    }
  }
  const escapeText = s => s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
  const escapeAttr = s => s.replace(/&/g, '&amp;').replace(/"/g, '&quot;');
  function serialize(n) {
    if (n instanceof Text) return escapeText(n.data);
    if (n instanceof Comment) return '<!--' + n.data + '-->';
    if (!(n instanceof Element)) return n._kids.map(serialize).join('');
    const attrs = [...n._attrs].map(([k, v]) => ' ' + k + '="' + escapeAttr(v) + '"').join('');
    if (VOID.has(n._tag)) return '<' + n._tag + attrs + '>';
    return '<' + n._tag + attrs + '>' + n._kids.map(serialize).join('') + '</' + n._tag + '>';
  }

  // --- the document ----------------------------------------------------------
  class HTMLDocument extends Node {
    get nodeType() { return 9; }
    get nodeName() { return '#document'; }
    get documentElement() { return this._kids.find(k => k instanceof Element) || null; }
    get head() { return this.documentElement && this.documentElement.querySelector('head'); }
    get body() { return this.documentElement && this.documentElement.querySelector('body'); }
    get title() {
      const t = this.documentElement && this.documentElement.querySelector('title');
      return t ? t.textContent.replace(/\s+/g, ' ').trim() : '';
    }
    set title(v) {
      let t = this.documentElement && this.documentElement.querySelector('title');
      if (!t) {
        t = this.createElement('title');
        if (this.head) this.head.appendChild(t);
      }
      t.textContent = String(v);
    }
    get children() { return this._kids.filter(k => k instanceof Element); }
    get activeElement() { return focused && focused.isConnected ? focused : this.body; }
    get readyState() { return ready; }
    get location() { return location; }
    set location(v) { location.href = v; }
    get defaultView() { return g; }
    get URL() { return location.href; }
    get documentURI() { return location.href; }
    get cookie() { return ''; }
    set cookie(_) {}
    get forms() { return this.querySelectorAll('form'); }
    get links() { return this.querySelectorAll('a[href]'); }
    get images() { return this.querySelectorAll('img'); }
    createElement(tag) {
      tag = String(tag);
      if (!/^[a-zA-Z][\w:-]*$/.test(tag)) throw new DOMException('not an element name', 'InvalidCharacterError');
      return new Element(tag);
    }
    createTextNode(data) { return new Text(data); }
    createComment(data) { return new Comment(data); }
    createDocumentFragment() { return new DocumentFragment(); }
    createEvent() { return new Event(''); }
    getElementById(id) {
      id = String(id);
      let found = null;
      const walk = n => {
        for (const k of n._kids) {
          if (k instanceof Element && k.getAttribute('id') === id) { found = k; return true; }
          if (walk(k)) return true;
        }
        return false;
      };
      walk(this);
      return found;
    }
    getElementsByTagName(t) { return query(this, String(t), false); }
    getElementsByClassName(c) { return this.documentElement ? this.documentElement.getElementsByClassName(c) : []; }
    getElementsByName(n) { return query(this, '[name="' + String(n).replace(/"/g, '') + '"]', false); }
    querySelector(s) { return query(this, s, true)[0] || null; }
    querySelectorAll(s) { return query(this, s, false); }
    hasFocus() { return true; }
  }
  for (const t of ['readystatechange']) handlerProperty(HTMLDocument.prototype, 'on' + t);
  let ready = 'loading';
  const document = new HTMLDocument();

  // --- forms: shown, edited and submitted to the page's scripts, never sent --
  function submitForm(form, submitter, events) {
    if (!form) return;
    if (events) dispatch(form, new SubmitEvent('submit', { bubbles: true, cancelable: true, submitter }));
    // There is nowhere to send it: KOs Browser sends no forms
  }
  // What a click does when nothing prevented it
  function activation(el, event) {
    const control = el.closest && el.closest('button, input');
    if (!control || control.disabled) return;
    const type = control.type;
    if (control._tag === 'button' ? type === 'submit' : type === 'submit')
      submitForm(control.form, control, true);
    else if (type === 'reset' && control.form) control.form.reset();
    void event;
  }
  function textual(el) {
    return el instanceof Element && el._tag === 'input' && !el.disabled &&
      !['submit', 'button', 'reset', 'hidden', 'checkbox', 'radio'].includes(el.type);
  }
  function edit(el, key, event) {
    let value = el.value;
    if (key === 'Backspace') {
      if (!value) return true;
      value = Array.from(value).slice(0, -1).join('');
    } else if (key === 'Enter') {
      submitForm(el.form, null, true);
      return true;
    } else if ([...key].length === 1 && !event.ctrlKey && !event.altKey) value += key;
    else return false;
    el._value = value;
    changed();
    dispatch(el, new InputEvent('input', { bubbles: true, data: key.length === 1 ? key : null,
                                           inputType: key === 'Backspace' ? 'deleteContentBackward' : 'insertText' }));
    return true;
  }

  // --- timers ----------------------------------------------------------------
  const timers = new Map();
  let nextId = 1;
  function addTimer(fn, delay, args, repeat) {
    if (typeof fn !== 'function') { const code = String(fn); fn = () => (0, eval)(code); }
    const id = nextId++;
    delay = larger(0, toNumber(delay) || 0);
    mapSet(timers, id, { fn, args, due: now() + delay, every: repeat ? larger(10, delay) : 0, order: id });
    return id;
  }
  function nextDue() {
    let due = -1;
    mapEach(timers, t => { if (due < 0 || t.due < due) due = t.due; });
    return due;
  }
  function runTimer(time) {
    let pick = null, pid = 0;
    mapEach(timers, (t, id) => {
      if (t.due <= time && (!pick || t.due < pick.due || (t.due === pick.due && t.order < pick.order))) {
        pick = t; pid = id;
      }
    });
    if (!pick) return;
    if (pick.every) { pick.due = larger(pick.due + pick.every, time); pick.order = nextId++; }
    else mapDelete(timers, pid);
    call(pick.fn, g, pick.args);
  }

  // --- fetch (#172) ------------------------------------------------------------
  // GET only, of the page's own origin: the renderer hands each request to
  // the browser, which resolves it against the page's address, refuses other
  // origins (after every redirect too) and fetches it. The body comes back
  // as text. Leaving the page cancels what is still running.
  const requests = new Map();  // id -> { resolve, reject, signal, abort }
  let outgoing = [];           // for the renderer: [id, address], or [id, null] to cancel
  let nextFetch = 1;
  const BAD_URL = /[\x00-\x1f\x7f]/;
  class AbortSignal extends EventTarget {
    constructor() { super(); this.aborted = false; this.reason = undefined; }
    throwIfAborted() { if (this.aborted) throw this.reason; }
    static abort(reason) { const c = new AbortController(); c.abort(reason); return c.signal; }
    static timeout(ms) {
      const c = new AbortController();
      addTimer(() => c.abort(new DOMException('The operation timed out.', 'TimeoutError')), ms, [], false);
      return c.signal;
    }
  }
  handlerProperty(AbortSignal.prototype, 'onabort');
  class AbortController {
    constructor() { this.signal = new AbortSignal(); }
    abort(reason) {
      const s = this.signal;
      if (s.aborted) return;
      s.aborted = true;
      s.reason = reason === undefined ? new DOMException('signal is aborted without reason', 'AbortError') : reason;
      dispatch(s, new Event('abort'));
    }
  }
  class Headers {
    constructor(init) {
      this._map = new Map();
      if (init instanceof Headers) init._map.forEach((v, k) => this._map.set(k, v));
      else if (Array.isArray(init)) for (const [k, v] of init) this.append(k, v);
      else if (init && typeof init === 'object') for (const k of Object.keys(init)) this.append(k, init[k]);
    }
    append(k, v) {
      k = String(k).toLowerCase();
      const old = this._map.get(k);
      this._map.set(k, old === undefined ? String(v) : old + ', ' + v);
    }
    set(k, v) { this._map.set(String(k).toLowerCase(), String(v)); }
    get(k) { const v = this._map.get(String(k).toLowerCase()); return v === undefined ? null : v; }
    has(k) { return this._map.has(String(k).toLowerCase()); }
    delete(k) { this._map.delete(String(k).toLowerCase()); }
    forEach(fn, self) { for (const [k, v] of this.entries()) fn.call(self, v, k, this); }
    entries() { return [...this._map].sort((a, b) => (a[0] < b[0] ? -1 : 1))[Symbol.iterator](); }
    keys() { return [...this._map.keys()].sort()[Symbol.iterator](); }
    values() { return [...this.entries()].map(e => e[1])[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
  }
  // The text as UTF-8 bytes
  function utf8(s) {
    const out = [];
    for (const ch of s) {
      const c = ch.codePointAt(0);
      if (c < 0x80) out.push(c);
      else if (c < 0x800) out.push(0xc0 | c >> 6, 0x80 | (c & 63));
      else if (c < 0x10000) out.push(0xe0 | c >> 12, 0x80 | (c >> 6 & 63), 0x80 | (c & 63));
      else out.push(0xf0 | c >> 18, 0x80 | (c >> 12 & 63), 0x80 | (c >> 6 & 63), 0x80 | (c & 63));
    }
    return new Uint8Array(out);
  }
  class Response {
    constructor(body, init) {
      init = init || {};
      this._body = body == null ? '' : String(body);
      this.status = init.status === undefined ? 200 : init.status | 0;
      this.statusText = init.statusText === undefined ? '' : String(init.statusText);
      this.headers = new Headers(init.headers);
      this.url = '';
      this.redirected = false;
      this.type = 'default';
      this.bodyUsed = false;
    }
    get ok() { return this.status >= 200 && this.status < 300; }
    _read() {
      if (this.bodyUsed) return Promise.reject(new TypeError('the body was already read'));
      this.bodyUsed = true;
      return Promise.resolve(this._body);
    }
    text() { return this._read(); }
    json() { return this._read().then(t => JSON.parse(t)); }
    arrayBuffer() { return this._read().then(t => utf8(t).buffer); }
    clone() {
      if (this.bodyUsed) throw new TypeError('the body was already read');
      const r = new Response(this._body, this);
      r.url = this.url; r.redirected = this.redirected; r.type = this.type;
      return r;
    }
  }
  function fetch(input, init) {
    return new Promise((resolve, reject) => {
      init = init || {};
      const address = input && typeof input === 'object' && 'url' in input ? String(input.url) : String(input);
      const method = String(init.method || 'GET').toUpperCase();
      if (method !== 'GET') throw new TypeError('fetch: KOs Browser fetches with GET only, not ' + method);
      if (init.body != null) throw new TypeError('fetch: a GET request has no body');
      const signal = init.signal || null;
      if (signal && signal.aborted) throw signal.reason;
      if (!address || address.length > limits.urlMax || BAD_URL.test(address))
        throw new TypeError('fetch: invalid address');
      if (requests.size >= limits.fetches) throw new TypeError('fetch: too many requests at once');
      const id = nextFetch++;
      const req = { resolve, reject, signal, abort: null };
      if (signal) {
        req.abort = () => {
          if (!mapHas(requests, id)) return;
          mapDelete(requests, id);
          outgoing.push([id, null]);
          reject(signal.reason);
        };
        signal.addEventListener('abort', req.abort, { once: true });
      }
      mapSet(requests, id, req);
      outgoing.push([id, address]);
    });
  }

  // --- window ----------------------------------------------------------------
  const url = String(limits.url || '');
  const parts = /^([a-z][\w+.-]*:)(?:\/\/([^\/?#]*))?([^?#]*)(\?[^#]*)?(#.*)?$/i.exec(url) || [];
  const location = {
    get href() { return url; },
    set href(v) { navigation = String(v); },
    get protocol() { return parts[1] || ''; },
    get host() { return parts[2] || ''; },
    get hostname() { return (parts[2] || '').replace(/:\d+$/, ''); },
    get port() { const m = /:(\d+)$/.exec(parts[2] || ''); return m ? m[1] : ''; },
    get pathname() { return parts[3] || ''; },
    get search() { return parts[4] || ''; },
    get hash() { return parts[5] || ''; },
    get origin() { return parts[2] ? parts[1] + '//' + parts[2] : 'null'; },
    assign(v) { navigation = String(v); },
    replace(v) { navigation = String(v); },
    reload() { navigation = url; },
    toString() { return url; },
  };
  const noop = () => {};
  const define = (name, value) => Object.defineProperty(g, name, { value, writable: true, configurable: true });
  // window is an event target too; unqualified calls get it as this
  for (const m of ['addEventListener', 'removeEventListener', 'dispatchEvent'])
    define(m, function (...a) { return EventTarget.prototype[m].apply(this === undefined ? g : this, a); });
  for (const t of ['load', 'error', 'keydown', 'keyup', 'click', 'submit', 'input'])
    Object.defineProperty(g, 'on' + t, Object.getOwnPropertyDescriptor(EventTarget.prototype, 'on' + t));
  define('window', g);
  define('self', g);
  define('globalThis', g);
  define('document', document);
  define('location', location);
  define('navigator', Object.freeze({ userAgent: 'KOs Browser', language: 'es-ES', languages: ['es-ES', 'en'],
                                       platform: 'KOs', onLine: true, cookieEnabled: false }));
  define('console', Object.freeze({ log: noop, info: noop, warn: noop, error: noop, debug: noop, trace: noop,
                                     dir: noop, table: noop, group: noop, groupEnd: noop, assert: noop }));
  define('performance', Object.freeze({ now: () => now() - limits.start, timeOrigin: Date.now() }));
  define('setTimeout', (fn, delay, ...args) => addTimer(fn, delay, args, false));
  define('setInterval', (fn, delay, ...args) => addTimer(fn, delay, args, true));
  define('clearTimeout', id => { mapDelete(timers, toNumber(id)); });
  define('clearInterval', id => { mapDelete(timers, toNumber(id)); });
  define('requestAnimationFrame', fn => addTimer(() => fn(now() - limits.start), 16, [], false));
  define('cancelAnimationFrame', id => { mapDelete(timers, toNumber(id)); });
  define('queueMicrotask', fn => {
    if (typeof fn !== 'function') throw new TypeError('queueMicrotask needs a function');
    Promise.resolve().then(() => call(fn, g, []));
  });
  define('fetch', fetch);
  define('alert', noop);
  define('confirm', () => false);
  define('prompt', () => null);
  define('getComputedStyle', el => new CSSStyleDeclaration(el));
  define('scrollTo', noop);
  define('scrollBy', noop);
  Object.defineProperty(g, 'innerWidth', { get: () => viewport[0], configurable: true });
  Object.defineProperty(g, 'innerHeight', { get: () => viewport[1], configurable: true });
  for (const [k, v] of Object.entries({ Node, Text, Comment, Element, HTMLElement: Element, HTMLDocument,
    Document: HTMLDocument, DocumentFragment, EventTarget, Event, CustomEvent, UIEvent, MouseEvent, KeyboardEvent,
    InputEvent, SubmitEvent, FocusEvent, DOMException, DOMTokenList, CSSStyleDeclaration, AbortController,
    AbortSignal, Headers, Response }))
    define(k, v);

  // --- the renderer's side ---------------------------------------------------
  function build(records) {
    const stack = [document];
    for (const rec of records.split('\x1e')) {
      if (!rec) continue;
      const f = rec.split('\x1f');
      const depth = f[0] | 0;
      if (depth < 1 || depth > stack.length) continue;
      stack.length = depth;
      const parent = stack[depth - 1];
      let node;
      if (f[1] === '#text') node = new Text(f[2] || '');
      else {
        node = new Element(f[1]);
        FIELDS.forEach((name, i) => { const v = f[3 + i]; if (v) node._attrs.set(name, v.slice(1)); });
      }
      parent._kids.push(node);
      node.parentNode = parent;
      stack.push(node);
    }
    // Scripts expect <html> holding a <head> and a <body>
    let html = document.children.find(e => e._tag === 'html');
    if (!html) {
      html = new Element('html');
      for (const k of document._kids) k.parentNode = html;
      html._kids = document._kids;
      document._kids = [html];
      html.parentNode = document;
    }
    let head = html._kids.find(e => e._tag === 'head');
    let body = html._kids.find(e => e._tag === 'body');
    if (!body) {
      body = new Element('body');
      body._kids = html._kids.filter(k => k !== head && !(k instanceof Element && k._tag === 'title'));
      for (const k of body._kids) k.parentNode = body;
      html._kids = html._kids.filter(k => !body._kids.includes(k));
      html._kids.push(body);
      body.parentNode = html;
    }
    if (!head) {
      head = new Element('head');
      html._kids.unshift(head);
      head.parentNode = html;
    }
    for (const t of html._kids.filter(k => k instanceof Element && k._tag === 'title')) {
      html._kids.splice(html._kids.indexOf(t), 1);
      head._kids.push(t);
      t.parentNode = head;
    }
    dirty = true;
    flatten();       // flat[] for events, until the first change is taken
    dirty = true;
  }
  // The tree as records, depth first; unknown elements pass their children up
  function flatten() {
    let out = '';
    flat = [null, document];
    let count = 2, budget = limits.nodes;
    const walk = (node, depth) => {
      const kids = node._kids;
      for (let n = 0; n < kids.length; ++n) {
        const k = kids[n];
        if (budget <= 0) return;
        if (k instanceof Text) {
          if (depth > limits.depth) continue;
          out += (count > 2 ? '\x1e' : '') + depth + '\x1f#text\x1f' + clean('' + k._data);
          flat[count++] = k;
          --budget;
          continue;
        }
        if (!(k instanceof Element)) continue;
        if (!setHas(KNOWN, k._tag)) { walk(k, depth); continue; }
        if (depth > limits.depth) continue;
        let rec = (count > 2 ? '\x1e' : '') + depth + '\x1f' + k._tag + '\x1f';
        for (let f = 0; f < FIELDS.length; ++f) {
          const name = FIELDS[f];
          let v = mapGet(k._attrs, name);
          if (name === 'value' && k._tag === 'input' && k._value !== undefined) v = k._value;
          if (name === 'style' && mapHas(k._attrs, 'hidden')) v = (v ? v + ';' : '') + 'display:none';
          rec += v === undefined ? '\x1f' : '\x1f=' + clean('' + v);
        }
        out += rec;
        flat[count++] = k;
        --budget;
        walk(k, depth + 1);
      }
    };
    walk(document, 1);
    dirty = false;
    flattened = true;
    return out;
  }
  // What the renderer reads after each task: dirty (1, 0), the next timer
  // (ms, -1 none), navigation ("" none, "=" + address), error ("" none),
  // then the fetches to start ("id\x1d=address") and cancel ("id\x1d"),
  // joined by \x1c
  function take() {
    const nav = navigation === null ? '' : '=' + clean(navigation);
    navigation = null;
    const error = firstError;
    firstError = '';
    let fetches = '';
    for (let i = 0; i < outgoing.length; ++i) {
      const o = outgoing[i];
      fetches += (i ? '\x1c' : '') + o[0] + '\x1d' + (o[1] === null ? '' : '=' + o[1]);
    }
    outgoing = [];
    return (dirty ? '1' : '0') + '\x1f' + nextDue() + '\x1f' + nav + '\x1f' + clean(error) + '\x1f' + fetches;
  }
  // After the task: the node to focus (element.focus(), or the focused one
  // under its new number after a flatten; 0 none), -1 unchanged
  function focusAgain() {
    const want = focusWanted || (flattened ? focused : null);
    const report = !!focusWanted || flattened;
    focusWanted = null;
    flattened = false;
    if (!report) return -1;
    let found = 0;
    if (want) for (let i = 2; i < flat.length; ++i) if (flat[i] === want) { found = i; break; }
    return found;
  }
  // What a click or a key focuses: a link, or a control
  function focusable(el) {
    for (let n = el; n instanceof Element; n = n.parentNode) {
      if ((n._tag === 'a' && n.hasAttribute('href')) || n._tag === 'button') return n;
      if (n._tag === 'input') return n.type === 'hidden' ? null : n;
    }
    return null;
  }
  const target = i => (i > 1 && flat[i] instanceof Node && flat[i].isConnected ? flat[i] : document.body || document);
  const keyCode = key => ({ Backspace: 8, Tab: 9, Enter: 13, Escape: 27, ' ': 32, ArrowLeft: 37, ArrowUp: 38,
    ArrowRight: 39, ArrowDown: 40, Delete: 46, Home: 36, End: 35 })[key] || (key.length === 1 ? key.toUpperCase().charCodeAt(0) : 0);
  const keyName = key => key.length === 1 ? (/[a-z]/i.test(key) ? 'Key' + key.toUpperCase() : /\d/.test(key) ? 'Digit' + key : key === ' ' ? 'Space' : '') : key;
  return {
    build,
    flatten,
    take,
    focusAgain,
    timer(time) { runTimer(time); },
    // A fetch ended: failure is why it failed ("" it did not); the response
    // otherwise
    fetched(id, failure, status, address, redirected, type, body) {
      const req = mapGet(requests, id);
      if (!req) return;
      mapDelete(requests, id);
      if (req.abort) req.signal.removeEventListener('abort', req.abort);
      if (failure) { req.reject(new TypeError('fetch: ' + failure)); return; }
      const r = new Response(body, { status, headers: type ? { 'content-type': type } : {} });
      r.url = address;
      r.redirected = !!redirected;
      r.type = 'basic';
      req.resolve(r);
    },
    // The page's scripts ran: DOMContentLoaded, then load
    ready() {
      ready = 'interactive';
      dispatch(document, new Event('DOMContentLoaded', { bubbles: true }));
      ready = 'complete';
      dispatch(g, new Event('load'));
    },
    focus(i) { focused = i > 1 && flat[i] instanceof Element ? flat[i] : null; },
    view(w, h) { viewport = [w | 0, h | 0]; },
    // A click on node i; bit 0: prevented, bit 1: a text field took the focus
    click(i, x, y) {
      const el = target(i);
      const e = new MouseEvent('click', { bubbles: true, cancelable: true, clientX: x, clientY: y, detail: 1 });
      e.isTrusted = true;
      const done = dispatch(el, e);
      if (done) {
        const f = focusable(el);
        if (f) focusWanted = f;
        activation(el, e);
      }
      return (done ? 0 : 1) | (done && textual(el) ? 2 : 0);
    },
    // A key on node i (the focused one, or the body); bit 0: prevented,
    // bit 1: a text field used it
    key(i, key, shift, ctrl, alt) {
      const el = target(i);
      const init = { key, code: keyName(key), keyCode: keyCode(key), bubbles: true, cancelable: true,
                     shiftKey: !!shift, ctrlKey: !!ctrl, altKey: !!alt };
      const e = new KeyboardEvent('keydown', init);
      e.isTrusted = true;
      const done = dispatch(el, e);
      let used = 0;
      if (done && textual(el)) used = edit(el, key, e) ? 2 : 0;
      else if (done && (key === 'Enter' || key === ' ') && el instanceof Element &&
               (el._tag === 'button' || (el._tag === 'input' && !textual(el)))) {
        el.click();                        // a focused button: as clicked
        used = 2;
      }
      const up = new KeyboardEvent('keyup', init);
      up.isTrusted = true;
      dispatch(el, up);
      return (done ? 0 : 1) | used;
    },
  };
})
