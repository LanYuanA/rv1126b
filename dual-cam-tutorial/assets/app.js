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

  // 3. Inline Learning Notes (Cloud SQLite when served via notes-server, localStorage fallback offline)
  initInlineNotes();
});

function initInlineNotes() {
  const main = document.querySelector("main.main");
  if (!main) return;

  const TOKEN_KEY = "rv1126b_notes_token";
  const LOCAL_KEY = "rv1126b_local_notes_v1";
  const pageKey = decodeURIComponent(location.pathname).replace(/^\/+/, "") || "index.html";

  let cloudMode = false;
  let unlocked = false;
  let notes = [];
  const anchorMap = new Map();

  // Toast helper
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

  // Tag annotatable blocks inside <main> with deterministic section-based anchor IDs
  const blocks = main.querySelectorAll(
    ":scope > h2, :scope > h3, :scope > p, :scope > ul, :scope > ol, :scope > pre, :scope > table, :scope > .callout, :scope > details.qa, :scope > .part-card"
  );
  let currentSec = "top";
  const secCounters = {};
  blocks.forEach((el) => {
    if (el.id) {
      currentSec = el.id;
    }
    const tag = el.tagName.toLowerCase();
    const key = `${currentSec}-${tag}`;
    secCounters[key] = (secCounters[key] || 0) + 1;
    const anchorId = el.id ? `id:${el.id}` : `${key}-${secCounters[key]}`;

    el.classList.add("note-anchor");
    el.dataset.noteAnchor = anchorId;

    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = "note-add-trigger";
    btn.textContent = "+ 记笔记";
    btn.title = "在此处插入学习笔记";
    btn.addEventListener("click", (e) => {
      e.stopPropagation();
      openEditor(anchorId, el);
    });
    el.appendChild(btn);

    const slot = document.createElement("div");
    slot.className = "note-slot";
    slot.dataset.noteSlot = anchorId;
    el.insertAdjacentElement("afterend", slot);

    anchorMap.set(anchorId, { el, slot });
  });

  // Floating toolbar + Drawer
  const fab = document.createElement("div");
  fab.className = "note-fab";

  const authBtn = document.createElement("button");
  authBtn.type = "button";
  authBtn.textContent = "检测同步...";

  const drawerBtn = document.createElement("button");
  drawerBtn.type = "button";
  drawerBtn.textContent = "本页笔记 (0)";

  fab.appendChild(authBtn);
  fab.appendChild(drawerBtn);
  document.body.appendChild(fab);

  const drawer = document.createElement("aside");
  drawer.className = "note-drawer";
  drawer.innerHTML = `
    <div class="note-drawer-head">
      <strong id="note-drawer-title">本页笔记</strong>
      <button type="button" class="note-ghost-btn" id="note-drawer-close">关闭</button>
    </div>
    <div class="note-drawer-list" id="note-drawer-list"></div>
  `;
  document.body.appendChild(drawer);
  const drawerList = drawer.querySelector("#note-drawer-list");
  drawer.querySelector("#note-drawer-close").addEventListener("click", () => {
    drawer.classList.remove("open");
  });
  drawerBtn.addEventListener("click", () => {
    drawer.classList.toggle("open");
  });

  function getToken() {
    return localStorage.getItem(TOKEN_KEY) || "";
  }

  function updateAuthButton() {
    if (!cloudMode) {
      authBtn.textContent = "本地笔记模式";
      authBtn.classList.remove("unlocked");
      return;
    }
    if (unlocked) {
      authBtn.textContent = "云端已解锁 ✓";
      authBtn.classList.add("unlocked");
    } else {
      authBtn.textContent = "解锁云端写笔记";
      authBtn.classList.remove("unlocked");
    }
  }

  async function promptUnlock() {
    if (!cloudMode) {
      showToast("当前为静态离线模式，笔记仅保存在本机浏览器");
      return true;
    }
    const input = window.prompt("请输入云端笔记写权限口令（输入一次自动保存在本机浏览器）：", getToken());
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
      showToast("口令验证通过，已解锁云端写笔记");
      return true;
    }
    showToast("口令错误，请重试");
    return false;
  }

  authBtn.addEventListener("click", () => {
    promptUnlock();
  });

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
      // ignore quota error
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

  function extractQuote(el) {
    const clone = el.cloneNode(true);
    clone.querySelectorAll(".note-add-trigger").forEach((b) => b.remove());
    return (clone.innerText || "").replace(/\s+/g, " ").trim().slice(0, 60);
  }

  async function openEditor(anchorId, el, existingNote = null) {
    if (cloudMode && !unlocked) {
      const ok = await promptUnlock();
      if (!ok) return;
    }
    const entry = anchorMap.get(anchorId);
    if (!entry) return;
    const oldEd = entry.slot.querySelector(".note-editor");
    if (oldEd) oldEd.remove();

    const editor = document.createElement("div");
    editor.className = "note-editor";
    editor.innerHTML = `
      <textarea placeholder="写下你的理解、疑问或实机现象（Ctrl+Enter 快速保存）..."></textarea>
      <div class="note-editor-bar">
        <span>${cloudMode ? "保存到云端 SQLite（跨电脑同步）" : "保存到本机浏览器"}</span>
        <div class="note-actions">
          <button type="button" class="note-ghost-btn" data-act="cancel">取消</button>
          <button type="button" class="note-primary-btn" data-act="save">保存笔记</button>
        </div>
      </div>
    `;
    const ta = editor.querySelector("textarea");
    if (existingNote) ta.value = existingNote.content;

    const doSave = async () => {
      const val = ta.value.trim();
      if (!val) {
        showToast("笔记内容不能为空");
        return;
      }
      try {
        if (existingNote) {
          await apiUpdateNote(existingNote.id, val);
          showToast("笔记已更新");
        } else {
          await apiCreateNote(anchorId, extractQuote(el), val);
          showToast("笔记已保存");
        }
        editor.remove();
        renderNotes();
      } catch (err) {
        showToast(err.message);
      }
    };

    editor.querySelector('[data-act="cancel"]').addEventListener("click", () => editor.remove());
    editor.querySelector('[data-act="save"]').addEventListener("click", doSave);
    ta.addEventListener("keydown", (e) => {
      if ((e.ctrlKey || e.metaKey) && e.key === "Enter") {
        e.preventDefault();
        doSave();
      }
    });

    entry.slot.appendChild(editor);
    ta.focus();
  }

  function renderNotes() {
    anchorMap.forEach(({ el, slot }) => {
      slot.querySelectorAll(".note-card").forEach((c) => c.remove());
      el.classList.remove("note-has-items");
    });

    notes.forEach((n) => {
      const entry = anchorMap.get(n.anchor);
      if (!entry) return;
      entry.el.classList.add("note-has-items");

      const card = document.createElement("div");
      card.className = "note-card";
      card.innerHTML = `
        <div class="note-card-header">
          <span>📝 笔记 · ${n.updated_at || n.created_at || ""}</span>
          <div class="note-actions">
            <button type="button" class="note-btn" data-act="edit">编辑</button>
            <button type="button" class="note-btn danger" data-act="del">删除</button>
          </div>
        </div>
        <div class="note-card-body"></div>
      `;
      card.querySelector(".note-card-body").textContent = n.content;

      card.querySelector('[data-act="edit"]').addEventListener("click", () => {
        openEditor(n.anchor, entry.el, n);
      });
      card.querySelector('[data-act="del"]').addEventListener("click", async () => {
        if (cloudMode && !unlocked) {
          const ok = await promptUnlock();
          if (!ok) return;
        }
        if (!window.confirm("确定删除这条笔记吗？")) return;
        try {
          await apiDeleteNote(n.id);
          renderNotes();
          showToast("笔记已删除");
        } catch (err) {
          showToast(err.message);
        }
      });

      const editor = entry.slot.querySelector(".note-editor");
      if (editor) {
        entry.slot.insertBefore(card, editor);
      } else {
        entry.slot.appendChild(card);
      }
    });

    // Update drawer & badge
    drawerBtn.textContent = `本页笔记 (${notes.length})`;
    drawerList.innerHTML = "";
    if (notes.length === 0) {
      drawerList.innerHTML = `<p style="color:var(--text-muted);font-size:13px;">本页暂无笔记。将鼠标移到正文任意段落上，点击右上角「+ 记笔记」即可插入。</p>`;
      return;
    }
    notes.forEach((n) => {
      const item = document.createElement("div");
      item.className = "note-drawer-item";
      item.innerHTML = `
        <div class="note-drawer-quote"></div>
        <div class="note-card-body"></div>
        <div style="font-size:11px;color:#92400e;margin-top:4px;">${n.updated_at || n.created_at || ""}</div>
      `;
      item.querySelector(".note-drawer-quote").textContent = n.quote ? `关联段落：${n.quote}` : `位置：${n.anchor}`;
      item.querySelector(".note-card-body").textContent = n.content;
      item.addEventListener("click", () => {
        const entry = anchorMap.get(n.anchor);
        if (entry) {
          entry.el.scrollIntoView({ behavior: "smooth", block: "center" });
          drawer.classList.remove("open");
        }
      });
      drawerList.appendChild(item);
    });
  }

  // Bootstrap: probe /api/health to detect cloud server mode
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
    renderNotes();
  })();
}
