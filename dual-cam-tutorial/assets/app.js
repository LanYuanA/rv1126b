document.addEventListener("DOMContentLoaded", () => {
  // Reading progress bar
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

  // Copy buttons for code blocks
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
});
