# Depth, Breadth & Verification Checklist

Every chapter written under `dual-cam-tutorial/chapters/` must satisfy all checks below before committing.

## 1. Knowledge Breadth ("先广后深、先通用后项目")

- [ ] **Motivation & Context**: Explains what problem existed before this subsystem/mechanism and why Linux designed it this way.
- [ ] **Full Architecture Diagram**: Includes at least one clean inline SVG diagram showing layers, data flow, or kernel call chains.
- [ ] **Core Data Structures & APIs**: Lists key kernel structs/APIs in structured tables with exact responsibilities, return values, and context constraints (process vs atomic/IRQ).
- [ ] **Complete Code Skeleton (where applicable)**: For driver/application frameworks (char dev, platform driver, I2C driver, V4L2 capture client, AVS pipeline, etc.), provides a full, self-contained, well-commented C template—not just isolated 3-line fragments.
- [ ] **Zero Bare Code Blocks**: Every single code snippet or template is immediately followed by a clear explanation of its key structs, core components, function call chain, and error-handling branches (never paste raw code directly before the next `<h2>`/`<h3>`).
- [ ] **Error Paths & Concurrency Boundaries**: Explains failure cleanup (`goto` / `devm_*`), locking/sleeping rules, and common real-world bugs.
- [ ] **Real-World Gotchas & Debugging Chain (`工程实战卡点、排查思路与解决记录`)**: Documents concrete engineering pitfalls encountered during coding, building, or on-board execution—recording exact symptoms, candidate hypotheses, verification commands, root cause, and resolution/trade-offs.
- [ ] **Project Mapping**: Connects every abstract concept back to RV1126B dual-IMX415 files, DTS nodes, and real hardware logs.

## 2. Source & On-Board Evidence Accuracy

- [ ] Every quoted kernel/SDK path and line number has been directly read from `atk_dlrv1126b_linux6.1_sdk/`.
- [ ] Every hardware log (`dmesg`, `media-ctl`, `v4l2-ctl`, `/proc/*`, `/sys/kernel/debug/*`) comes from real execution on the connected RV1126B board.
- [ ] Temporary files created on the board stay under `/tmp/rv1126b-*` (tmpfs) and are explicitly reported; running services (`rkaiq_3A_server`) remain undisturbed.

## 3. Publication Quality

- [ ] Uses `../assets/style.css` and `../assets/app.js` with working code copy buttons and collapsible `<details class="qa">` review cards.
- [ ] Zero chat metaphors, classroom terms, or internal process chatter in public HTML.
- [ ] Includes 3–4 deep `本节复盘` Q&A items that test causal understanding rather than rote memorization.
- [ ] Sidebar links, `index.html` progress count, and prev/next `.chapter-nav` links are all consistent.
