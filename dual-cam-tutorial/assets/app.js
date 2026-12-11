document.addEventListener("DOMContentLoaded", () => {
  // 1. Reading progress bar
  const bar = document.querySelector(".read-progress");
  if (bar) {
    const update = () => {
      const h = document.documentElement;
      const total = h.scrollHeight - h.clientHeight;
      const pct = total > 0 ? (h.scrollTop / total) * 100 : 0;
      bar.style.width = `${Math.min(100, Math.max(0, pct))}%`;
    };
    window.addEventListener("scroll", update, { passive: true });
    update();
  }

  // 2. Copy buttons for code blocks
  document.querySelectorAll(".copy-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      const header = btn.closest(".code-header");
      const pre = header ? header.nextElementSibling : null;
      const code = pre ? pre.innerText : "";
      if (!code) return;
      navigator.clipboard.writeText(code).then(() => {
        const old = btn.textContent;
        btn.textContent = "已复制";
        setTimeout(() => {
          btn.textContent = old;
        }, 1500);
      });
    });
  });

  // 3. Word-style Right-Margin Annotations (Text Selection Highlight + Paragraph Anchor)
  initWordComments();
});

function initWordComments() {
  const layout = document.querySelector(".layout");
  const main = document.querySelector("main.main");
  if (!layout || !main) return;

  const TOKEN_KEY = "rv1126b_notes_token";
  const LOCAL_KEY = "rv1126b_local_notes_v1";
  const RAIL_COLLAPSE_KEY = "rv1126b_rail_collapsed_v1";
  const RAIL_WIDTH_KEY = "rv1126b_rail_width_v1";
  const pageKey = decodeURIComponent(location.pathname).replace(/^\/+/, "") || "index.html";

  let cloudMode = false;
  let unlocked = false;
  let notes = [];
  let activeNoteId = null;
  let pendingEditor = null; // { anchorId, quote, existingNote, el, pageY, isFreeNote }
  const anchorMap = new Map();
  const blockList = [];

  // Restore saved rail width & collapse state
  const savedWidth = Number(localStorage.getItem(RAIL_WIDTH_KEY) || 0);
  if (savedWidth >= 230 && savedWidth <= 580) {
    document.documentElement.style.setProperty("--rail-w", `${savedWidth}px`);
  }

  // Toast
  const toast = document.createElement("div");
  toast.className = "note-toast";
  document.body.appendChild(toast);
  let toastTimer = null;
  function showToast(msg) {
    toast.textContent = msg;
    toast.classList.add("show");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => toast.classList.remove("show"), 2200);
  }

  // Build right-margin Word comment rail (collapsible + resizable + blank-area insert)
  layout.classList.add("has-comment-rail");
  const rail = document.createElement("aside");
  rail.className = "comment-rail";
  rail.innerHTML = `
    <div class="comment-rail-resizer" id="rail-resizer" title="左右拖动调整批注栏宽度"></div>
    <div class="comment-rail-header">
      <div class="comment-rail-row">
        <span id="rail-title">批注 (0)</span>
        <div style="display:flex;gap:5px;align-items:center;">
          <button type="button" class="rail-add-btn" id="rail-quick-add" title="在当前阅读位置插入一条自由批注">＋ 记一笔</button>
          <button type="button" class="rail-icon-btn" id="rail-collapse-btn" title="收起批注栏，扩大阅读视野">⟫ 收起</button>
        </div>
      </div>
      <div class="comment-rail-row">
        <span style="font-size:11px;font-weight:400;color:var(--text-muted);">划词 / 双击空白 / 点此栏空白插入</span>
        <button type="button" class="rail-auth-btn" id="rail-auth-btn">检测同步...</button>
      </div>
    </div>
    <div class="comment-rail-stage" id="rail-stage" title="点击此处空白区域可在对应位置插入批注"></div>
  `;
  layout.appendChild(rail);

  const railTitle = rail.querySelector("#rail-title");
  const authBtn = rail.querySelector("#rail-auth-btn");
  const railStage = rail.querySelector("#rail-stage");
  const railResizer = rail.querySelector("#rail-resizer");
  const collapseBtn = rail.querySelector("#rail-collapse-btn");
  const quickAddBtn = rail.querySelector("#rail-quick-add");

  // Desktop expand pill when rail is collapsed
  const expandPill = document.createElement("button");
  expandPill.type = "button";
  expandPill.className = "rail-expand-pill";
  expandPill.textContent = "💬 展开批注 (0)";
  document.body.appendChild(expandPill);

  function setRailCollapsed(collapsed) {
    layout.classList.toggle("rail-collapsed", collapsed);
    expandPill.classList.toggle("visible", collapsed);
    localStorage.setItem(RAIL_COLLAPSE_KEY, collapsed ? "1" : "0");
    if (!collapsed) {
      setTimeout(() => layoutRailCards(), 30);
    }
  }

  collapseBtn.addEventListener("click", () => setRailCollapsed(true));
  expandPill.addEventListener("click", () => setRailCollapsed(false));

  if (localStorage.getItem(RAIL_COLLAPSE_KEY) === "1") {
    setRailCollapsed(true);
  }

  // Drag-to-resize rail width
  let draggingRail = false;
  railResizer.addEventListener("mousedown", (e) => {
    e.preventDefault();
    draggingRail = true;
    railResizer.classList.add("dragging");
    document.body.classList.add("rail-resizing");
  });
  document.addEventListener("mousemove", (e) => {
    if (!draggingRail) return;
    const newW = Math.min(580, Math.max(230, window.innerWidth - e.clientX));
    document.documentElement.style.setProperty("--rail-w", `${newW}px`);
    layoutRailCards();
  });
  document.addEventListener("mouseup", () => {
    if (!draggingRail) return;
    draggingRail = false;
    railResizer.classList.remove("dragging");
    document.body.classList.remove("rail-resizing");
    const curW = parseInt(getComputedStyle(document.documentElement).getPropertyValue("--rail-w"), 10);
    if (curW >= 230 && curW <= 580) {
      localStorage.setItem(RAIL_WIDTH_KEY, String(curW));
    }
  });

  // Mobile / narrow-screen toggle button
  const mobileBtn = document.createElement("button");
  mobileBtn.type = "button";
  mobileBtn.className = "note-mobile-toggle";
  mobileBtn.textContent = "💬 批注 (0)";
  mobileBtn.addEventListener("click", () => {
    setRailCollapsed(false);
    rail.classList.toggle("mobile-open");
  });
  document.body.appendChild(mobileBtn);

  // Floating popover for text selection
  const selPop = document.createElement("button");
  selPop.type = "button";
  selPop.className = "note-sel-popover";
  selPop.textContent = "💬 添加批注";
  document.body.appendChild(selPop);

  // Tag annotatable blocks inside <main> (including diagrams & hero)
  const blocks = main.querySelectorAll(
    ":scope > section.hero, :scope > .stats-grid, :scope > .diagram-box, :scope > h2, :scope > h3, :scope > p, :scope > ul, :scope > ol, :scope > pre, :scope > table, :scope > .callout, :scope > details.qa, :scope > .part-card"
  );
  let currentSec = "top";
  const secCounters = {};
  blocks.forEach((el) => {
    if (el.id) currentSec = el.id;
    const tag = el.tagName.toLowerCase();
    const key = `${currentSec}-${tag}`;
    secCounters[key] = (secCounters[key] || 0) + 1;
    const anchorId = el.id ? `id:${el.id}` : `${key}-${secCounters[key]}`;

    el.classList.add("note-anchor");
    el.dataset.noteAnchor = anchorId;

    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = "note-add-trigger";
    btn.textContent = "💬 批注";
    btn.title = "在右侧插入针对此处的批注";
    btn.addEventListener("click", (e) => {
      e.stopPropagation();
      openCommentEditor(anchorId, "", el, null, null, true);
    });
    el.appendChild(btn);

    anchorMap.set(anchorId, el);
    blockList.push({ anchorId, el });
  });

  // Find nearest annotatable block for any clientY (supports blank-space insertion!)
  function findNearestBlock(clientY) {
    let best = blockList[0] || null;
    let bestDist = Infinity;
    for (const item of blockList) {
      const r = item.el.getBoundingClientRect();
      const mid = (r.top + r.bottom) / 2;
      const dist = clientY >= r.top && clientY <= r.bottom ? 0 : Math.abs(mid - clientY);
      if (dist < bestDist) {
        bestDist = dist;
        best = item;
      }
    }
    return best;
  }

  // Quick add button in rail header: anchor to current viewport reading block
  quickAddBtn.addEventListener("click", () => {
    const target = findNearestBlock(Math.min(window.innerHeight * 0.28, 220));
    if (!target) return;
    openCommentEditor(target.anchorId, "", target.el, null, null, true);
  });

  // Click blank space directly inside the right comment rail stage to insert a note at that exact Y!
  railStage.addEventListener("click", (e) => {
    if (e.target !== railStage) return;
    const target = findNearestBlock(e.clientY);
    if (!target) return;
    openCommentEditor(target.anchorId, "", target.el, null, e.clientY + window.scrollY, true);
  });

  // Double-click blank space in <main> (when no text is selected) to insert a note right there
  main.addEventListener("dblclick", (e) => {
    const sel = window.getSelection();
    if (sel && sel.toString().trim().length > 0) return;
    if (e.target.closest("a, button, input, textarea, summary, pre, code")) return;
    const target = findNearestBlock(e.clientY);
    if (!target) return;
    openCommentEditor(target.anchorId, "", target.el, null, e.clientY + window.scrollY, true);
  });

  // Track text selection inside <main>
  let pendingSelection = null;
  function hideSelPop() {
    selPop.style.display = "none";
  }

  document.addEventListener("mouseup", (e) => {
    if (e.target === selPop) return;
    setTimeout(() => {
      const sel = window.getSelection();
      if (!sel || sel.isCollapsed) {
        hideSelPop();
        return;
      }
      const text = sel.toString().replace(/\s+/g, " ").trim();
      if (!text || text.length < 1) {
        hideSelPop();
        return;
      }
      const range = sel.getRangeAt(0);
      const common = range.commonAncestorContainer;
      const hostEl = common.nodeType === 1 ? common : common.parentElement;
      if (!hostEl || !main.contains(hostEl)) {
        hideSelPop();
        return;
      }
      const anchorEl = hostEl.closest(".note-anchor");
      if (!anchorEl || !anchorEl.dataset.noteAnchor) {
        hideSelPop();
        return;
      }
      const rect = range.getBoundingClientRect();
      if (rect.width === 0 && rect.height === 0) {
        hideSelPop();
        return;
      }
      pendingSelection = {
        anchorId: anchorEl.dataset.noteAnchor,
        quote: text.slice(0, 160),
        el: anchorEl,
        targetY: rect.top + window.scrollY,
      };
      selPop.style.left = `${Math.min(window.innerWidth - 70, Math.max(70, rect.left + rect.width / 2))}px`;
      selPop.style.top = `${Math.max(44, rect.top - 8)}px`;
      selPop.style.display = "block";
    }, 10);
  });

  document.addEventListener("mousedown", (e) => {
    if (e.target !== selPop) hideSelPop();
  });

  selPop.addEventListener("click", () => {
    if (!pendingSelection) return;
    const { anchorId, quote, el, targetY } = pendingSelection;
    hideSelPop();
    window.getSelection().removeAllRanges();
    openCommentEditor(anchorId, quote, el, null, targetY);
  });

  // Auth helpers
  function getToken() {
    return localStorage.getItem(TOKEN_KEY) || "";
  }

  function updateAuthButton() {
    if (!cloudMode) {
      authBtn.textContent = "本地离线模式";
      authBtn.classList.remove("unlocked");
      return;
    }
    if (unlocked) {
      authBtn.textContent = "云端已解锁 ✓";
      authBtn.classList.add("unlocked");
    } else {
      authBtn.textContent = "解锁写批注";
      authBtn.classList.remove("unlocked");
    }
  }

  async function promptUnlock() {
    if (!cloudMode) {
      showToast("当前为静态离线模式，批注保存在本机浏览器");
      return true;
    }
    const input = window.prompt("请输入云端批注写权限口令（输入一次自动保存）：", getToken());
    if (input === null) return false;
    const token = input.trim();
    if (!token) {
      localStorage.removeItem(TOKEN_KEY);
      unlocked = false;
      updateAuthButton();
      showToast("已锁定写权限");
      return false;
    }
    const res = await fetch("/api/auth/verify", {
      method: "POST",
      headers: { "X-Notes-Token": token },
    });
    if (res.ok) {
      localStorage.setItem(TOKEN_KEY, token);
      unlocked = true;
      updateAuthButton();
      showToast("口令验证通过，已解锁云端写批注");
      return true;
    }
    showToast("口令错误，请重试");
    return false;
  }

  authBtn.addEventListener("click", () => {
    promptUnlock();
  });

  // Storage & API
  function loadLocalNotes() {
    try {
      const all = JSON.parse(localStorage.getItem(LOCAL_KEY) || "{}");
      return Array.isArray(all[pageKey]) ? all[pageKey] : [];
    } catch {
      return [];
    }
  }

  function saveLocalNotes(list) {
    try {
      const all = JSON.parse(localStorage.getItem(LOCAL_KEY) || "{}");
      all[pageKey] = list;
      localStorage.setItem(LOCAL_KEY, JSON.stringify(all));
    } catch {
      // ignore
    }
  }

  async function apiCreateNote(anchor, quote, content) {
    if (!cloudMode) {
      const ts = new Date().toLocaleString("zh-CN");
      const item = { id: Date.now(), page: pageKey, anchor, quote, content, created_at: ts, updated_at: ts };
      notes.push(item);
      saveLocalNotes(notes);
      return item;
    }
    const res = await fetch("/api/notes", {
      method: "POST",
      headers: { "Content-Type": "application/json", "X-Notes-Token": getToken() },
      body: JSON.stringify({ page: pageKey, anchor, quote, content }),
    });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || "保存失败");
    notes.push(data.note);
    return data.note;
  }

  async function apiUpdateNote(id, content) {
    if (!cloudMode) {
      const item = notes.find((n) => n.id === id);
      if (item) {
        item.content = content;
        item.updated_at = new Date().toLocaleString("zh-CN");
        saveLocalNotes(notes);
      }
      return;
    }
    const res = await fetch(`/api/notes/${id}`, {
      method: "PUT",
      headers: { "Content-Type": "application/json", "X-Notes-Token": getToken() },
      body: JSON.stringify({ content }),
    });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || "更新失败");
    const idx = notes.findIndex((n) => n.id === id);
    if (idx >= 0) notes[idx] = data.note;
  }

  async function apiDeleteNote(id) {
    if (!cloudMode) {
      notes = notes.filter((n) => n.id !== id);
      saveLocalNotes(notes);
      return;
    }
    const res = await fetch(`/api/notes/${id}`, {
      method: "DELETE",
      headers: { "X-Notes-Token": getToken() },
    });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || "删除失败");
    notes = notes.filter((n) => n.id !== id);
  }

  // Safely highlight matched quote inside anchor block without breaking DOM structure
  function clearMarks() {
    main.querySelectorAll("mark.note-mark").forEach((m) => {
      const parent = m.parentNode;
      while (m.firstChild) parent.insertBefore(m.firstChild, m);
      parent.removeChild(m);
      parent.normalize();
    });
  }

  function highlightQuoteInElement(el, quote, noteId) {
    if (!quote || quote.length < 1) return null;
    const walker = document.createTreeWalker(el, NodeFilter.SHOW_TEXT, {
      acceptNode(node) {
        if (!node.nodeValue || !node.nodeValue.trim()) return NodeFilter.FILTER_REJECT;
        const p = node.parentElement;
        if (!p || p.classList.contains("note-add-trigger") || p.tagName === "MARK") {
          return NodeFilter.FILTER_REJECT;
        }
        return NodeFilter.FILTER_ACCEPT;
      },
    });

    // Try direct match inside a single text node first (fast & preserves all inline tags)
    let node;
    const textNodes = [];
    while ((node = walker.nextNode())) {
      textNodes.push(node);
      const idx = node.nodeValue.indexOf(quote);
      if (idx !== -1) {
        const range = document.createRange();
        range.setStart(node, idx);
        range.setEnd(node, idx + quote.length);
        const mark = document.createElement("mark");
        mark.className = "note-mark";
        mark.dataset.noteId = String(noteId);
        mark.addEventListener("click", (e) => {
          e.stopPropagation();
          setActiveNote(noteId, true);
        });
        range.surroundContents(mark);
        return mark;
      }
    }

    // Fallback: match across adjacent text nodes (e.g., spans containing <code> or <strong>)
    let combined = "";
    const spans = [];
    for (const tn of textNodes) {
      const start = combined.length;
      combined += tn.nodeValue;
      spans.push({ tn, start, end: combined.length });
    }
    const pos = combined.indexOf(quote);
    if (pos !== -1) {
      const endPos = pos + quote.length;
      let firstMark = null;
      for (const s of spans) {
        const ovStart = Math.max(pos, s.start);
        const ovEnd = Math.min(endPos, s.end);
        if (ovStart < ovEnd) {
          const range = document.createRange();
          range.setStart(s.tn, ovStart - s.start);
          range.setEnd(s.tn, ovEnd - s.start);
          const mark = document.createElement("mark");
          mark.className = "note-mark";
          mark.dataset.noteId = String(noteId);
          mark.addEventListener("click", (e) => {
            e.stopPropagation();
            setActiveNote(noteId, true);
          });
          range.surroundContents(mark);
          if (!firstMark) firstMark = mark;
        }
      }
      return firstMark;
    }
    return null;
  }

  function setActiveNote(noteId, scrollCardIntoView = false) {
    activeNoteId = noteId;
    main.querySelectorAll("mark.note-mark.active").forEach((m) => m.classList.remove("active"));
    main.querySelectorAll(".note-anchor.active-anchor").forEach((a) => a.classList.remove("active-anchor"));
    railStage.querySelectorAll(".comment-card.active").forEach((c) => c.classList.remove("active"));

    if (noteId == null) return;
    const marks = main.querySelectorAll(`mark.note-mark[data-note-id="${noteId}"]`);
    if (marks.length > 0) {
      marks.forEach((m) => m.classList.add("active"));
    } else {
      const n = notes.find((x) => x.id === noteId);
      const anchorEl = n ? anchorMap.get(n.anchor) : null;
      if (anchorEl) anchorEl.classList.add("active-anchor");
    }

    const card = railStage.querySelector(`.comment-card[data-note-id="${noteId}"]`);
    if (card) {
      if (scrollCardIntoView && layout.classList.contains("rail-collapsed")) {
        setRailCollapsed(false);
      }
      card.classList.add("active");
      if (scrollCardIntoView) {
        rail.classList.add("mobile-open");
        card.scrollIntoView({ behavior: "smooth", block: "nearest" });
      }
    }
  }

  function getRelativeTop(targetEl) {
    const stageRect = railStage.getBoundingClientRect();
    const targetRect = targetEl.getBoundingClientRect();
    return Math.max(0, targetRect.top - stageRect.top);
  }

  function layoutRailCards() {
    const items = Array.from(railStage.querySelectorAll(".comment-card, .comment-editor-card"));
    if (items.length === 0) return;

    items.sort((a, b) => Number(a.dataset.desiredTop || 0) - Number(b.dataset.desiredTop || 0));

    let nextMinTop = 0;
    const GAP = 12;
    for (const card of items) {
      const desired = Number(card.dataset.desiredTop || 0);
      const top = Math.max(desired, nextMinTop);
      card.style.top = `${top}px`;
      const h = card.offsetHeight || 96;
      nextMinTop = top + h + GAP;
    }
    railStage.style.minHeight = `${Math.max(400, nextMinTop + 40)}px`;
  }

  async function openCommentEditor(anchorId, quote, el, existingNote = null, pageY = null, isFreeNote = false) {
    if (layout.classList.contains("rail-collapsed")) {
      setRailCollapsed(false);
    }
    if (cloudMode && !unlocked) {
      const ok = await promptUnlock();
      if (!ok) return;
    }
    pendingEditor = { anchorId, quote, el, existingNote, pageY, isFreeNote };
    rail.classList.add("mobile-open");
    renderAll();
  }

  function renderAll() {
    clearMarks();
    railStage.innerHTML = "";

    const markMap = new Map();
    notes.forEach((n) => {
      const anchorEl = anchorMap.get(n.anchor);
      if (anchorEl && n.quote) {
        const firstMark = highlightQuoteInElement(anchorEl, n.quote, n.id);
        if (firstMark) markMap.set(n.id, firstMark);
      }
    });

    railTitle.textContent = `批注 (${notes.length})`;
    mobileBtn.textContent = `💬 批注 (${notes.length})`;
    expandPill.textContent = `💬 展开批注 (${notes.length})`;

    if (notes.length === 0 && !pendingEditor) {
      railStage.innerHTML = `
        <div class="comment-empty">
          <strong>批注使用方式</strong><br/>
          • <strong>划词批注</strong>：选中正文任意文字，点弹出按钮高亮批注；<br/>
          • <strong>空白/任意处批注</strong>：直接点击<strong>右侧本栏空白处</strong>、双击正文空白处，或点右上角 <strong>＋ 记一笔</strong>；<br/>
          • <strong>收起/拉伸</strong>：点 <strong>⟫ 收起</strong> 隐藏边栏，拖动左侧竖线可自由调节宽度。
        </div>
      `;
      return;
    }

    // Render existing comment cards
    notes.forEach((n) => {
      if (pendingEditor && pendingEditor.existingNote && pendingEditor.existingNote.id === n.id) {
        return; // replaced inline by editor card
      }
      const targetEl = markMap.get(n.id) || anchorMap.get(n.anchor);
      if (!targetEl) return;

      const card = document.createElement("div");
      card.className = "comment-card";
      card.dataset.noteId = String(n.id);
      card.dataset.desiredTop = String(Math.round(getRelativeTop(targetEl)));

      const quoteHtml = n.quote
        ? `<div class="comment-quote">“${escapeHtml(n.quote)}”</div>`
        : `<div class="comment-quote">段落批注 · ${escapeHtml(n.anchor)}</div>`;

      card.innerHTML = `
        ${quoteHtml}
        <div class="comment-body"></div>
        <div class="comment-meta">
          <span>${n.updated_at || n.created_at || ""}</span>
          <div class="note-actions">
            <button type="button" class="note-btn" data-act="edit">编辑</button>
            <button type="button" class="note-btn danger" data-act="del">删除</button>
          </div>
        </div>
      `;
      card.querySelector(".comment-body").textContent = n.content;

      card.addEventListener("click", () => {
        setActiveNote(n.id, false);
        targetEl.scrollIntoView({ behavior: "smooth", block: "center" });
      });

      card.querySelector('[data-act="edit"]').addEventListener("click", (e) => {
        e.stopPropagation();
        openCommentEditor(n.anchor, n.quote, anchorMap.get(n.anchor), n);
      });

      card.querySelector('[data-act="del"]').addEventListener("click", async (e) => {
        e.stopPropagation();
        if (cloudMode && !unlocked) {
          const ok = await promptUnlock();
          if (!ok) return;
        }
        if (!window.confirm("确定删除这条批注吗？")) return;
        try {
          await apiDeleteNote(n.id);
          if (activeNoteId === n.id) activeNoteId = null;
          renderAll();
          showToast("批注已删除");
        } catch (err) {
          showToast(err.message);
        }
      });

      railStage.appendChild(card);
    });

    // Render active editor card aligned with selection/anchor
    if (pendingEditor) {
      const { anchorId, quote, el, existingNote, pageY, isFreeNote } = pendingEditor;
      const stageTopDoc = railStage.getBoundingClientRect().top + window.scrollY;
      const desiredTop =
        pageY != null
          ? Math.max(0, Math.round(pageY - stageTopDoc))
          : el
          ? Math.round(getRelativeTop(el))
          : 0;

      const ed = document.createElement("div");
      ed.className = "comment-editor-card";
      ed.dataset.desiredTop = String(desiredTop);
      const showLabelInput = !existingNote && (isFreeNote || !quote);
      const headerHtml = showLabelInput
        ? `<input type="text" class="comment-label-input" placeholder="可选：给这条自由批注起个小标题（留空则按位置标注）" value="${escapeHtml(quote || "")}" />`
        : `<div class="comment-quote">${quote ? `“${escapeHtml(quote)}”` : `📍 位置批注 · ${escapeHtml(anchorId)}`}</div>`;
      ed.innerHTML = `
        ${headerHtml}
        <textarea placeholder="写下你的批注或实验记录（Ctrl+Enter 快速保存）..."></textarea>
        <div class="comment-editor-bar">
          <span>${cloudMode ? "云端 SQLite 同步" : "本机保存"}</span>
          <div class="note-actions">
            <button type="button" class="note-ghost-btn" data-act="cancel">取消</button>
            <button type="button" class="note-primary-btn" data-act="save">保存</button>
          </div>
        </div>
      `;
      const ta = ed.querySelector("textarea");
      const labelInput = ed.querySelector(".comment-label-input");
      if (existingNote) ta.value = existingNote.content;

      const doSave = async () => {
        const val = ta.value.trim();
        if (!val) {
          showToast("批注内容不能为空");
          return;
        }
        const finalQuote = labelInput ? labelInput.value.trim() : quote;
        try {
          if (existingNote) {
            await apiUpdateNote(existingNote.id, val);
            activeNoteId = existingNote.id;
            showToast("批注已更新");
          } else {
            const created = await apiCreateNote(anchorId, finalQuote, val);
            activeNoteId = created.id;
            showToast("批注已保存");
          }
          pendingEditor = null;
          renderAll();
        } catch (err) {
          showToast(err.message);
        }
      };

      ed.querySelector('[data-act="cancel"]').addEventListener("click", () => {
        pendingEditor = null;
        renderAll();
      });
      ed.querySelector('[data-act="save"]').addEventListener("click", doSave);
      ta.addEventListener("keydown", (e) => {
        if ((e.ctrlKey || e.metaKey) && e.key === "Enter") {
          e.preventDefault();
          doSave();
        } else if (e.key === "Escape") {
          pendingEditor = null;
          renderAll();
        }
      });

      railStage.appendChild(ed);
      setTimeout(() => ta.focus(), 20);
    }

    layoutRailCards();
    if (activeNoteId != null) setActiveNote(activeNoteId, false);
  }

  function escapeHtml(s) {
    return String(s)
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  // Re-align cards on window resize or <details> toggle
  window.addEventListener("resize", () => layoutRailCards());
  main.addEventListener("toggle", () => setTimeout(layoutRailCards, 20), true);

  // Bootstrap
  (async () => {
    if (location.protocol === "http:" || location.protocol === "https:") {
      try {
        const h = await fetch("/api/health", { cache: "no-store" });
        if (h.ok) {
          const info = await h.json();
          if (info && info.ok) {
            cloudMode = true;
            if (getToken()) {
              const v = await fetch("/api/auth/verify", {
                method: "POST",
                headers: { "X-Notes-Token": getToken() },
              });
              unlocked = v.ok;
            }
            const r = await fetch(`/api/notes?page=${encodeURIComponent(pageKey)}`, { cache: "no-store" });
            if (r.ok) {
              const data = await r.json();
              notes = data.notes || [];
            }
          }
        }
      } catch {
        cloudMode = false;
      }
    }
    if (!cloudMode) {
      notes = loadLocalNotes();
    }
    updateAuthButton();
    renderAll();
  })();
}
