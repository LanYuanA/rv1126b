---
name: embedded-linux-tutorial-author
description: >-
  Author, verify, and publish deep, publication-grade embedded Linux driver and
  multimedia HTML guide chapters for RV1126B (dual IMX415, Linux 6.1). Use this
  skill whenever writing, rewriting, or expanding chapters in dual-cam-tutorial/,
  running on-board hardware/kernel verification to back a chapter, or publishing
  chapter updates to GitHub Pages.
---

# Embedded Linux Tutorial Authoring Workflow

Produce publication-grade technical HTML chapters in `dual-cam-tutorial/chapters/`
that combine **complete, first-principles Linux kernel/driver theory** with
**verified local SDK source code** and **real on-board RV1126B measurements**.

## Core Principle: Port-From-Scratch, Build-Deploy-Run, Broad-to-Deep

Assume the reader is **porting an unadapted camera/peripheral to a new board from scratch**, NOT passively inspecting a pre-working factory demo.

- **Build-Deploy-Run Mandate**: Every Part/topic with executable C code, kernel modules (`.ko`), I2C/V4L2/RKVPSS/MPP/AVS tools, or IQ/performance tuning MUST write real source files in `dual-cam-tutorial/examples/`, cross-compile them with the real toolchain/kernel build tree, push them to the RV1126B board, execute them live, and record actual compile/run logs, failures, and Before→After A/B measurements.
- **Honest Verification Ledger**: Never disguise read-only checks (`cat /proc/...`) or static SDK reading as hands-on compiled execution. Clearly label any uncompiled/unflashed item as `[待上板实编验证]` with the exact reason/precondition.

Never write skeletal outlines or bullet-only summaries. Every chapter MUST follow
the **General Linux Mechanism First → Project Concrete Mapping Second** structure
detailed in [references/depth-checklist.md](./references/depth-checklist.md):

1. **Problem & Architecture**: Explain *why* the mechanism exists, its full Linux
   subsystem layering, and draw an inline SVG diagram.
2. **Complete General Knowledge**: Cover core kernel structs, full call chains,
   standard API tables, concurrency/failure boundaries, and a **complete,
   annotated standard driver or C code skeleton** when applicable.
3. **Project Source & Hardware Mapping**: Ground the theory in exact files and
   line numbers from `atk_dlrv1126b_linux6.1_sdk/` and real command outputs from
   the physical RV1126B board.
   - **Zero Bare Code Blocks Rule**: Every code excerpt or standard skeleton
     MUST be followed immediately by a structured breakdown explaining its
     key **components/structs**, **critical fields/arguments**, **exact call
     chain**, and **failure/rollback paths**. Never drop a code block directly
     before the next heading without explaining how it works.
4. **Verification & Troubleshooting**: Provide reproducible commands and a
   layered troubleshooting matrix.
5. **Review Q&A (`本节复盘`)**: Include 3–4 collapsible `<details class="qa">`
   deep-dive technical questions and thorough answers.

## Publication Tone Rules

- Write strictly as a **public-facing professional engineering reference**.
- **NEVER** include chat metaphors, meta-commentary, or classroom labels (e.g.,
  no "老师带学", "参考正点原子范本", "面试不会被问住", "课程/讲义", "不赶进度").
- Distinguish verified on-board measurements from static code inspection or
  unverified hypotheses; never fabricate logs, metrics, or kernel outputs.

## Step-by-Step Procedure

### Step 1: Collect Real Evidence First (On-Board + Local SDK)

Before writing a single line of HTML:

1. **Verify local SDK source** in `atk_dlrv1126b_linux6.1_sdk/`:
   - Locate exact file paths, function names, and line numbers.
   - Check DTS nodes in `kernel-6.1/arch/arm64/boot/dts/rockchip/rv1126b-alientek.dtsi`
     and `rv1126b-alientek-nodisplay.dts`.
2. **Run safe, read-only on-board checks** via Windows ADB on port `5038`:
   ```bash
   adb.exe -P 5038 devices -l
   adb.exe -P 5038 -s <serial> shell "<single-line read-only commands>" < /dev/null
   ```
   - Always pass `< /dev/null` and single-line shell strings to `adb.exe` from WSL
     to prevent stdin hangs.
   - Never stop `rkaiq_3A_server`, flash partitions, or reboot without explicit user
     approval (see `AGENT.md` Section 4).

### Step 2: Author the Chapter HTML

1. Start from [resources/chapter-template.html](./resources/chapter-template.html)
   so styling, sidebar, reading progress bar, copy buttons, and breadcrumbs stay
   100% consistent across `dual-cam-tutorial/`.
2. Verify all requirements in [references/depth-checklist.md](./references/depth-checklist.md).
3. Ensure zero non-technical meta wording remains in the HTML.

### Step 3: Update Navigation & Progress Trackers

1. Link the new chapter in `dual-cam-tutorial/index.html` (both sidebar and main
   part card) and update the total `X / 38 节` counter.
2. Update the previous chapter's `下一节` link in `.chapter-nav`.
3. Update the corresponding status line in `mynote/07-双摄IMX415深度学习路线与教程.md`.

### Step 4: Validate, Commit, and Publish

1. Run a quick link and wording sanity check:
   ```bash
   grep -n -E "老师|正点原子|面试|课程|讲义" dual-cam-tutorial/chapters/<new-file>.html || echo "CLEAN"
   ```
2. Commit with a structured Chinese commit message (背景 / 修改逻辑 / 结果 / 影响范围)
   targeting ONLY the modified files on `dual-imx415-tutorial`.
3. Push to trigger GitHub Pages auto-deployment (authorized in `AGENT.md` Section 7
   for `dual-imx415-tutorial` only), and sync static HTML to the public notes
   server (preserving `data/notes.db`):
   ```bash
   git push origin dual-imx415-tutorial
   ./notes-server/sync-to-server.sh
   ```
