/* ZV-E10 ASTRA FLASHER — Client Controller */
(() => {
  "use strict";

  const state = {
    transport: "fastboot",
    offline: null,
    statusVersion: 0,
    hardwareDeferred: false,
    backupWarning: "尚未检查默认备份目录。请手动确认原厂备份可用。",
    activeJobId: null,
    lastJob: null,
    starting: false,
    probing: false,
    auditVersion: 0,
    diffVersion: 0,
    auditBusy: false,
    diffBusy: false,
    lastDiff: null,
    inputError: "",
    lastAudit: null,
    pendingConfirmAction: null,
    requireWbiAck: false,
    sse: null,
  };

  const $ = (id) => document.getElementById(id);

  function fmtBytes(n) {
    if (!Number.isFinite(n) || n <= 0) return "0 B";
    const mib = n / (1024 * 1024);
    if (mib >= 1) return `${mib.toFixed(2)} MiB`;
    return `${(n / 1024).toFixed(1)} KiB`;
  }

  function fmtDuration(sec) {
    if (!Number.isFinite(sec) || sec <= 0) return "—";
    const s = Math.round(sec);
    const m = Math.floor(s / 60);
    const r = s % 60;
    return m > 0 ? `${m}分${String(r).padStart(2, "0")}秒` : `${r}秒`;
  }

  function appendLog(line) {
    const el = $("terminalLog");
    if (!el) return;
    const ts = new Date().toLocaleTimeString("zh-CN", { hour12: false });
    el.textContent += `\n[${ts}] ${line}`;
    if (el.textContent.length > 120000) {
      el.textContent = el.textContent.slice(-90000);
    }
    el.scrollTop = el.scrollHeight;
  }

  async function api(path, opts = {}) {
    const init = {
      method: opts.method || "GET",
      headers: { "Content-Type": "application/json" },
    };
    if (opts.body !== undefined) {
      init.body = JSON.stringify(opts.body);
    }
    const resp = await fetch(path, init);
    const data = await resp.json().catch(() => ({ ok: false, error: `HTTP ${resp.status}` }));
    if (!resp.ok || data.ok === false) {
      throw new Error(data.error || `请求失败 (${resp.status})`);
    }
    return data;
  }

  function initBlockMap(count = 300) {
    const map = $("blockMap");
    if (!map) return;
    map.innerHTML = "";
    const frag = document.createDocumentFragment();
    for (let i = 0; i < count; i++) {
      const cell = document.createElement("div");
      cell.className = "b-cell s0";
      frag.appendChild(cell);
    }
    map.appendChild(frag);
  }

  function renderBlockStates(states) {
    const map = $("blockMap");
    if (!map || !Array.isArray(states) || states.length === 0) return;
    if (map.children.length !== states.length) {
      initBlockMap(states.length);
    }
    for (let i = 0; i < states.length; i++) {
      const code = states[i] || 0;
      const cls = `b-cell s${code}`;
      if (map.children[i].className !== cls) {
        map.children[i].className = cls;
      }
    }
  }

  function setPill(id, ledClass, valText) {
    const pill = $(id);
    if (!pill) return;
    const led = pill.querySelector(".led");
    const val = pill.querySelector(".tel-val");
    if (led) led.className = `led ${ledClass}`;
    if (val) val.textContent = valText;
  }

  function updateTransportUI(transport) {
    if (transport !== state.transport) clearProbe();
    state.transport = transport;
    document.querySelectorAll(".t-tab").forEach((btn) => {
      const active = btn.dataset.transport === transport;
      btn.classList.toggle("active", active);
      btn.setAttribute("aria-selected", active ? "true" : "false");
    });
    document.querySelectorAll(".transport-pane").forEach((pane) => {
      pane.classList.toggle("active", pane.id === `pane-${transport}`);
    });
    const labels = {
      fastboot: "当前通道：有线 Fastboot (18D1:4EE0)",
      wifi: "当前通道：Wi-Fi 无线 (zve10_agent TCP 7777)",
      usb_jiritsu: "当前通道：有线 USB 开机模式（仅用于自检/备份/部署 Wi-Fi Agent）",
    };
    $("activeTransportLabel").textContent = labels[transport] || transport;
    $("optAutoResetFuseWrap").classList.toggle("hidden", transport !== "wifi");
    syncControls();
  }

  function syncControls() {
    const busy = Boolean(state.activeJobId || state.starting || state.probing);
    const locked = busy || state.offline !== false;
    const usb = state.transport === "usb_jiritsu";
    const wifi = state.transport === "wifi";
    const diff = document.querySelector('input[name="flashMode"]:checked').value === "diff";
    const audited = Boolean(state.lastAudit?.ready_to_flash && state.lastAudit.sha256);
    const hasBase = Boolean($("diffBaseInput").value.trim());
    const ready = !busy && !usb && audited && (!diff || (hasBase && Boolean(state.lastDiff)));
    const addressMissing = wifi && !$("wifiIpInput").value.trim();
    const invalidPort = wifi && !$("wifiPortInput").validity.valid;
    const emptyDiff = diff && state.lastDiff?.changed_chunks === 0;
    $("btnAuditImage").disabled = state.auditBusy;
    $("btnComputeDiff").disabled = state.diffBusy || !audited || !hasBase;
    $("btnDryRun").disabled = !ready || invalidPort;
    $("btnStartFlash").disabled = locked || !ready || addressMissing || invalidPort || emptyDiff;
    for (const id of ["btnProbeFastboot", "btnProbeUsb", "btnPicoInject", "btnUsbDoctor", "btnUsbResetFuse", "btnDeployWifiAgent"]) {
      $(id).disabled = locked;
    }
    $("btnRefreshSystem").disabled = busy;
    $("btnWifiScan").disabled = locked || invalidPort;
    $("btnProbeWifi").disabled = $("btnRunBackup").disabled = locked || addressMissing || invalidPort;
    $("btnRestoreFactory").disabled = $("btnRestoreWbi").disabled = locked || state.transport !== "fastboot";
    $("btnExtractLogs").disabled = locked || usb || addressMissing || invalidPort;
    $("btnWifiReboot").disabled = locked || !wifi || addressMissing || invalidPort;
    const hint = $("runHint");
    hint.classList.toggle("ready", ready && !emptyDiff && !invalidPort && (!addressMissing || state.offline));
    hint.classList.toggle("error", Boolean(state.inputError || invalidPort));
    hint.textContent = state.inputError || (
      busy ? "任务或设备探测进行中，请等待结束。" :
      invalidPort ? "Wi-Fi 端口应为 1–65535 的整数。" :
      usb ? "USB 开机模式支持备份。刷写请切换至 Fastboot 或 Wi-Fi。" :
      state.auditBusy ? "正在检查镜像、内部文件与摘要…" :
      !audited ? "请先选择镜像并通过离线体检。" :
      state.diffBusy ? "正在核对目标和基准，计算变化的区块…" :
      diff && !state.lastDiff ? "请选择基准镜像，点击「预估差量」后核对变化范围。" :
      emptyDiff ? "目标与基准相同，无需写入。" :
      state.offline ? "体检通过。当前仅可离线预演，不会连接相机。" :
      state.offline === null ? "尚未确认服务状态，硬件操作已锁定。" :
      addressMissing ? "可离线预演；实际写入前需填写相机 IP。" :
      "体检通过。建议先预演，并核实原厂备份、相机型号和电量。"
    );
  }

  function invalidateDiff() {
    state.diffVersion++;
    state.lastDiff = null;
    state.diffBusy = false;
    state.inputError = "";
    $("diffSummary").classList.add("hidden");
    syncControls();
  }

  function invalidateAudit() {
    state.auditVersion++;
    state.auditBusy = false;
    state.lastAudit = null;
    $("auditCard").classList.add("hidden");
    invalidateDiff();
  }

  function clearProbe() {
    $("probeStateChip").textContent = "待探测";
    $("probeStateChip").className = "status-chip chip-idle";
    for (const id of ["telIdentity", "telSuperblock", "telWbi", "telFailV2", "probeNotes"]) $(id).textContent = "—";
  }

  async function refreshSystemStatus() {
    const version = ++state.statusVersion;
    try {
      const [h, s] = await Promise.all([api("/api/health"), api("/api/system/status")]);
      if (version !== state.statusVersion) return;
      state.offline = h.offline !== false;
      state.hardwareDeferred = Boolean(s.hardware_deferred);
      $("offlineBanner").classList.toggle("hidden", !state.offline);
      $("btnRefreshSystem").textContent = state.offline ? "↻ 刷新备份" : "↻ 刷新硬件";
      $("appVersion").textContent = `v${h.version}`;
      setPill(
        "pillFastboot",
        s.usb_fastboot?.present ? "led-ok" : "led-off",
        s.usb_fastboot?.present ? "已就绪" : "未连接"
      );
      const mscOn = s.usb_msc?.msc_present || s.usb_msc?.service_present;
      setPill("pillUsbMsc", mscOn ? "led-ok" : "led-off", mscOn ? "已连接" : "未连接");

      const a15Ok = Boolean(s.backup_status?.nflasha15?.valid);
      const a5Ok = Boolean(s.backup_status?.nflasha5?.valid);
      const issues = [];
      if (!a15Ok) issues.push("nflasha15.bin 缺失、尺寸或文件头异常");
      else if (!s.backup_status.nflasha15.known_factory) issues.push("nflasha15.bin 未确认匹配已知原厂摘要");
      if (!a5Ok) issues.push("nflasha5.bin 缺失、尺寸或 WBI1 文件头异常");
      state.backupWarning = issues.length ? `默认备份目录 firmware/backup/：${issues.join("；")}。\n请先核实其他位置的原厂备份；没有备份请取消。` : "";
      $("pillBackup").title = state.backupWarning || "a15 匹配已知原厂摘要；a5 尺寸和文件头正常，仍需人工确认来自本机。";
      if (!issues.length) {
        setPill("pillBackup", "led-ok", "a15 原厂 · a5 格式通过");
      } else if (a15Ok && a5Ok) {
        setPill("pillBackup", "led-warn", "待核对来源");
      } else if (a15Ok || a5Ok) {
        setPill("pillBackup", "led-warn", a15Ok ? "待核对 a5" : "待核对 a15");
      } else {
        setPill("pillBackup", "led-err", "缺失或异常");
      }
      if (state.offline) {
        setPill("pillFastboot", "led-off", "已禁用");
        setPill("pillUsbMsc", "led-off", "已禁用");
      } else if (state.hardwareDeferred) {
        setPill("pillFastboot", "led-warn", "探测暂停");
        setPill("pillUsbMsc", "led-warn", "探测暂停");
      } else if (s.usb_fastboot?.error) {
        setPill("pillFastboot", "led-warn", "不可用");
        $("pillFastboot").title = s.usb_fastboot.error;
      }

      const sel = $("picoPortSelect");
      const prev = sel.value;
      sel.innerHTML = "";
      const ports = s.serial_ports || [];
      if (ports.length === 0) {
        sel.add(new Option(state.offline ? "离线模式 · 串口已禁用" : state.hardwareDeferred ? "串口探测暂停" : "未检测到串口（请插入 Pico）", ""));
      } else {
        ports.forEach((p) => {
          const opt = document.createElement("option");
          opt.value = p.port;
          opt.textContent = `${p.port} · ${p.description || "Serial"}${p.is_pico_candidate ? " ★Pico" : ""}`;
          sel.appendChild(opt);
        });
        if (prev && ports.some((p) => p.port === prev)) {
          sel.value = prev;
        }
      }
    } catch (err) {
      if (version !== state.statusVersion) return;
      state.offline = null;
      if (state.pendingConfirmAction) closeSafetyModal();
      appendLog(`[!] 刷新本机硬件状态失败: ${err.message}`);
    } finally {
      syncControls();
    }
  }

  async function scanLocalImages() {
    try {
      const data = await api("/api/images/scan");
      for (const [id, input] of [["imageSelect", "imagePathInput"], ["diffBaseSelect", "diffBaseInput"]]) {
        const sel = $(id);
        sel.replaceChildren(new Option(`请选择${id === "imageSelect" ? "目标" : "基准"}镜像（${data.images.length} 个候选）`, ""));
        for (const img of data.images) {
          const opt = new Option(`[${img.category}] ${img.name} (${fmtBytes(img.size_bytes)})`, img.path);
          opt.title = img.path;
          opt.selected = img.path === $(input).value.trim();
          sel.appendChild(opt);
        }
      }
    } catch (err) {
      appendLog(`[!] 扫描本地镜像失败: ${err.message}`);
    }
  }

  function renderAudit(audit) {
    state.lastAudit = audit;
    $("auditCard").classList.remove("hidden");
    const badge = $("auditReadyBadge");
    badge.textContent = audit.ready_to_flash ? "离线体检通过" : "体检未通过 · 禁止刷写";
    badge.className = `audit-badge ${audit.ready_to_flash ? "pass" : "fail"}`;
    $("auditResolvedPath").textContent = audit.resolved_bin_path || audit.path;
    $("auditSize").textContent = `${Number(audit.size_bytes || 0).toLocaleString()} B ${audit.size_ok ? "✅" : "❌"}`;

    const sb = audit.superblock;
    $("auditSb").textContent = sb && sb.valid_ext2
      ? `0xEF53 · ${sb.blocks_count.toLocaleString()} 块${sb.label ? ` (${sb.label})` : ""}`
      : "无效 ext2 ❌";

    $("auditLibObj").textContent =
      audit.libobj_matches_stock === true ? "原厂一致 ✅" :
      audit.libobj_matches_stock === false ? "与原厂不一致 ⚠️" : "未检出";

    $("auditDualSo").textContent =
      audit.appfwboot_matches_leaktracer === true ? "同步一致 ✅" :
      audit.appfwboot_matches_leaktracer === false ? "不一致 ⚠️" : "不适用";

    $("auditSha256").textContent = audit.sha256 || "—";
    $("auditShaSums").textContent =
      audit.sha256sums_match === true ? "SHA256SUMS 核验一致 ✅" :
      audit.sha256sums_match === false ? "SHA256SUMS 不匹配 ❌" : "无匹配的校验清单";

    const filesEl = $("auditInternalFiles");
    filesEl.innerHTML = "";
    (audit.internal_files || []).forEach((f) => {
      const span = document.createElement("span");
      span.className = `file-chip ${f.exists ? "ok" : "miss"}`;
      span.textContent = `${f.path} ${f.exists ? `(${fmtBytes(f.size)})` : "缺失"}`;
      filesEl.appendChild(span);
    });

    const alertsEl = $("auditAlerts");
    alertsEl.innerHTML = "";
    (audit.errors || []).forEach((e) => {
      const div = document.createElement("div");
      div.className = "alert-err";
      div.textContent = `❌ ${e}`;
      alertsEl.appendChild(div);
    });
    (audit.warnings || []).forEach((w) => {
      const div = document.createElement("div");
      div.className = "alert-warn";
      div.textContent = `⚠️ ${w}`;
      alertsEl.appendChild(div);
    });
  }

  async function runAudit() {
    const path = $("imagePathInput").value.trim() || $("imageSelect").value.trim();
    if (!path) {
      appendLog("[!] 请先选择一个本地镜像文件或输入路径");
      return;
    }
    $("imagePathInput").value = path;
    invalidateAudit();
    const version = state.auditVersion;
    state.auditBusy = true;
    syncControls();
    appendLog(`[*] 正在离线体检镜像: ${path} ...`);
    try {
      const res = await api("/api/images/audit", { method: "POST", body: { path, compute_sha256: true } });
      if (version !== state.auditVersion) return;
      renderAudit(res.audit);
      appendLog(`[+] 镜像体检完成: ready_to_flash=${res.audit.ready_to_flash}`);
    } catch (err) {
      if (version !== state.auditVersion) return;
      state.inputError = err.message;
      appendLog(`[!] 镜像体检失败: ${err.message}`);
    } finally {
      if (version === state.auditVersion) state.auditBusy = false;
      syncControls();
    }
  }

  async function runDiffPreview() {
    const image_path = $("imagePathInput").value.trim();
    const base_path = $("diffBaseInput").value.trim();
    const chunk_kb = Number($("optChunkKb").value || 256);
    if (!image_path || !base_path) {
      appendLog("[!] 请先同时填写目标镜像路径与差分基准镜像路径");
      return;
    }
    invalidateDiff();
    const version = state.diffVersion;
    state.diffBusy = true;
    syncControls();
    appendLog(`[*] 正在计算差量区块 (${chunk_kb} KiB)...`);
    try {
      const res = await api("/api/images/diff", {
        method: "POST",
        body: { image_path, base_path, chunk_kb, expected_sha256: state.lastAudit.sha256 },
      });
      if (version !== state.diffVersion) return;
      const d = state.lastDiff = res.diff;
      const box = $("diffSummary");
      box.classList.remove("hidden");
      box.textContent =
        `差异块: ${d.changed_chunks} / ${d.total_chunks} (${fmtBytes(d.changed_bytes)}) · ` +
        `Sparse 分片: ${d.sparse_slices} · 写入估时（不含回读）: Fastboot ${fmtDuration(d.est_fastboot_sec)} / Wi-Fi ${fmtDuration(d.est_wifi_sec)}`;
      appendLog(`[+] 差量计算完成: ${d.changed_chunks} 块变更 (${fmtBytes(d.changed_bytes)})`);
    } catch (err) {
      if (version !== state.diffVersion) return;
      state.inputError = err.message;
      appendLog(`[!] 差量计算失败: ${err.message}`);
    } finally {
      if (version === state.diffVersion) state.diffBusy = false;
      syncControls();
    }
  }

  function renderProbeResult(probe) {
    const chip = $("probeStateChip");
    if (probe.connected) {
      chip.textContent = `已连接 (${probe.transport})`;
      chip.className = "status-chip chip-ok";
    } else {
      chip.textContent = "未连通";
      chip.className = "status-chip chip-err";
    }
    $("telIdentity").textContent = probe.identity || probe.address || "—";
    if (probe.superblock && probe.superblock.valid_ext2) {
      $("telSuperblock").textContent = `${probe.superblock.label} (${probe.superblock.blocks_count.toLocaleString()} blks)`;
    } else if (probe.superblock) {
      $("telSuperblock").textContent = `异常 magic=0x${probe.superblock.magic.toString(16)}`;
    } else {
      $("telSuperblock").textContent = "—";
    }
    if (probe.wbi) {
      $("telWbi").textContent = probe.wbi.present ? (probe.wbi.matches_factory === false ? "WBI1 与本地备份不同" : "已识别 WBI1 头") : "WBI1 头异常";
    } else {
      $("telWbi").textContent = "—";
    }
    $("telFailV2").textContent = probe.fail_v2 !== null && probe.fail_v2 !== undefined ? String(probe.fail_v2) : "—";

    const lines = [];
    if (probe.error) lines.push(`错误: ${probe.error}`);
    (probe.notes || []).forEach((n) => lines.push(`• ${n}`));
    $("probeNotes").textContent = lines.length ? lines.join("\n") : "探测完成，设备状态正常。";
  }

  async function probeDevice(transport) {
    if (state.offline !== false || state.probing || state.activeJobId || state.starting) return;
    const body = { transport };
    if (transport === "wifi") {
      body.ip = $("wifiIpInput").value.trim();
      body.port = Number($("wifiPortInput").value || 7777);
      if (!body.ip) {
        appendLog("[!] 请先输入相机 IP 或点击“扫描局域网 7777”");
        return;
      }
    }
    appendLog(`[*] 正在探测 ${transport} 通道...`);
    state.probing = true;
    clearProbe();
    syncControls();
    try {
      const res = await api("/api/device/probe", { method: "POST", body });
      if (transport !== state.transport || (transport === "wifi" &&
        (body.ip !== $("wifiIpInput").value.trim() || body.port !== Number($("wifiPortInput").value || 7777)))) return;
      renderProbeResult(res.probe);
      appendLog(`[+] 探测结果: connected=${res.probe.connected} ${res.probe.identity || ""}`);
    } catch (err) {
      appendLog(`[!] 探测失败: ${err.message}`);
    } finally {
      state.probing = false;
      syncControls();
    }
  }

  async function scanWifi() {
    const port = Number($("wifiPortInput").value || 7777);
    state.probing = true;
    syncControls();
    const wrap = $("wifiScanResults");
    wrap.innerHTML = `<div class="kv-k">正在并发扫描本机局域网 TCP ${port}（执行 PING→PONG 核验）...</div>`;
    appendLog(`[*] 扫描局域网 Wi-Fi Agent (TCP ${port})...`);
    try {
      const res = await api(`/api/wifi/scan?port=${encodeURIComponent(port)}`);
      const list = res.devices || [];
      wrap.innerHTML = "";
      if (list.length === 0) {
        wrap.innerHTML = `<div class="kv-k">未发现运行 zve10_agent.so 的相机（确认已拔掉 USB 线且相机已连 Wi-Fi）。</div>`;
        appendLog("[*] Wi-Fi 扫描完成：未发现目标相机");
        return;
      }
      list.forEach((dev) => {
        const item = document.createElement("div");
        item.className = "wifi-item";
        item.textContent = `${dev.ip}:${dev.port} · ${dev.latency_ms} ms · 点击选用`;
        item.addEventListener("click", () => {
          if (state.probing || state.activeJobId || state.starting || state.offline !== false) return;
          $("wifiIpInput").value = dev.ip;
          $("wifiPortInput").value = dev.port;
          probeDevice("wifi");
        });
        wrap.appendChild(item);
      });
      appendLog(`[+] Wi-Fi 扫描发现 ${list.length} 台相机: ${list.map((d) => d.ip).join(", ")}`);
    } catch (err) {
      wrap.textContent = `扫描失败: ${err.message}`;
      appendLog(`[!] Wi-Fi 扫描失败: ${err.message}`);
    } finally {
      state.probing = false;
      syncControls();
    }
  }

  function isWriteJob(job) {
    return job && (job.kind === "restore_factory" || job.kind === "restore_wbi" ||
      (job.kind === "flash" && !job.dry_run && !job.result?.dry_run));
  }

  function renderResult(job) {
    const box = $("jobResult");
    const r = job.result;
    box.className = "result-panel hidden";
    box.textContent = "";
    if (!r) {
      if (job.state === "cancelled" && isWriteJob(job)) {
        box.className = "result-panel warning";
        box.textContent = "中止不会撤销已写入的数据，分区可能不完整。请保持供电和连接，先核对设备、镜像与断点，勿直接重启相机。";
      }
      return;
    }
    const lines = [];
    if (r.dry_run) {
      const units = r.pending_slices ?? r.pending_chunks;
      const resumed = r.resumed_slices ?? r.resumed_chunks;
      lines.push(`离线预演完成 · ${r.mode === "diff" ? "差量" : "全量"} · 未连接相机，未写入分区`,
        `预计写入 ${fmtBytes(r.pending_bytes)}（${units} 个${job.transport === "wifi" ? "块" : "分片"}） · 断点 ${resumed} 个 · 写入估时 ${fmtDuration(r.estimate_sec)}（不含回读）`,
        `镜像：${r.image} · SHA-256 ${r.image_sha256}`);
      if (r.changed_bytes === 0) lines.push("两个本地镜像相同，无需写入。");
      else if (resumed || r.mode === "diff") lines.push("实际写入前还会在设备上核对待跳过区间。");
    } else if (job.kind === "flash" || job.kind === "restore_factory") {
      const flash = r.flash || r;
      const status = flash.verified_sha256 ? "全分区 SHA-256 回读一致" :
        flash.verify ? `本次写入回读通过 ${flash.verified_chunks} 块` : "未执行写后回读校验";
      lines.push(`已写入 ${fmtBytes(flash.bytes_written)} · ${status}`, `SHA-256 ${flash.image_sha256}`);
      box.classList.toggle("warning", !flash.verify);
    } else if (r.output_dir) {
      lines.push(`保存目录：${r.output_dir}`);
      if (job.kind === "backup") {
        for (const p of r.partitions || []) lines.push(`${p.partition} · ${fmtBytes(p.size_bytes)} · ${p.sha256}`);
      } else if (job.kind === "extract_logs") {
        const count = r.extracted_count ?? r.files?.length ?? 0;
        lines.push(count ? `提取日志 ${count} 份` : "未提取到日志，请检查所选通道和日志位置。");
        if (!count) box.classList.add("warning");
        const analyses = r.analyses || (r.partitions || []).flatMap(p => p.analysis || []);
        for (const a of analyses) {
          if (a.result?.text) lines.push(`${a.path}：${a.result.text.slice(0, 1500)}`);
        }
      }
    } else if (job.kind === "restore_wbi" && r.verified) {
      lines.push(`WBI1 已回读核验 · ${r.written_bytes} B · SHA-256 ${r.sha256}`);
    } else if (job.kind === "usb_doctor") {
      lines.push(r.output || r.error || "自检完成");
    }
    if (r.rebooted === true) lines.push("已发送相机重启指令。");
    for (const note of [...(r.notes || []), ...(r.errors || [])]) lines.push(String(note));
    if (r.errors?.length) box.classList.add("warning");
    if (lines.length) {
      box.textContent = lines.join("\n");
      box.classList.remove("hidden");
    }
  }

  function renderJob(job) {
    if (!job) return;
    const running = job.state === "queued" || job.state === "running";
    // POST 的 queued 响应有时晚于 SSE 的最终结果，重连时也可能收到旧事件。
    const prev = state.lastJob;
    if (prev && (job.started_at < prev.started_at || (job.job_id === prev.job_id &&
        (job.updated_at < prev.updated_at || (prev.finished_at && running))))) return;
    if (prev?.job_id !== job.job_id) {
      initBlockMap();
      if (running && state.pendingConfirmAction) closeSafetyModal();
    }
    state.lastJob = job;
    state.activeJobId = running ? job.job_id : null;
    syncControls();

    const chip = $("jobStateChip");
    const mapChip = {
      queued: ["排队中", "chip-run"],
      running: ["执行中", "chip-run"],
      succeeded: ["已完成", "chip-ok"],
      failed: ["失败", "chip-err"],
      cancelled: ["已取消", "chip-err"],
    };
    const [txt, cls] = mapChip[job.state] || [job.state, "chip-idle"];
    chip.textContent = `${txt} · ${job.dry_run || job.result?.dry_run ? "预演" : job.kind} / ${job.transport}`;
    chip.className = `status-chip ${cls}`;

    $("jobPhase").textContent = job.phase || job.kind;
    const pct = Math.max(0, Math.min(job.state === "succeeded" ? 100 : 99.9, job.progress_pct || 0));
    $("jobPct").textContent = `${pct.toFixed(1)}%`;
    $("jobSpeed").textContent = `${Number(job.speed_mbps || 0).toFixed(2)} MiB/s`;
    $("jobEta").textContent = fmtDuration(job.eta_sec);
    $("jobBytes").textContent = job.bytes_total
      ? `${fmtBytes(job.bytes_done)} / ${fmtBytes(job.bytes_total)}`
      : `${job.done_units || 0} / ${job.total_units || 0}`;
    $("jobProgressBar").style.width = `${pct}%`;
    $("jobMessage").textContent = job.error ? `错误: ${job.error}` : (job.message || "");
    $("jobMessage").classList.toggle("error", Boolean(job.error));
    $("btnCancelJob").classList.toggle("hidden", !running);
    $("btnCancelJob").disabled = !running || Boolean(job.cancel_requested);
    $("btnCancelJob").textContent = running && job.cancel_requested ? "等待停止…" : "请求中止";
    renderResult(job);

    if (Array.isArray(job.block_states) && job.block_states.length) {
      renderBlockStates(job.block_states);
    }
    if (!running && (!prev?.finished_at || prev.job_id !== job.job_id)) {
      if (job.kind === "backup" || state.hardwareDeferred) refreshSystemStatus();
      if (job.kind === "backup") scanLocalImages();
      if (isWriteJob(job) || job.kind === "reboot_camera") clearProbe();
    }
  }

  async function startJobDirect(kind, transport, params, safetyAck = null) {
    if (state.starting || state.activeJobId || state.probing) return;
    if (state.offline !== false && !(kind === "flash" && params.dry_run === true)) return;
    state.starting = true;
    syncControls();
    try {
      const res = await api("/api/jobs/start", {
        method: "POST",
        body: { kind, transport, params, safety_ack: safetyAck },
      });
      renderJob(res.job);
      $("monitor").scrollIntoView({ block: "nearest" });
      appendLog(`[+] 已启动任务 ${res.job.job_id} (${kind} @ ${transport})`);
    } catch (err) {
      if (!state.activeJobId) $("jobResult").classList.add("hidden");
      $("jobMessage").textContent = `启动失败：${err.message}`;
      $("jobMessage").classList.add("error");
      appendLog(`[!] 启动任务失败: ${err.message}`);
    } finally {
      state.starting = false;
      syncControls();
    }
  }

  function openSafetyModal({ title, subtitle, summary, requireWbiAck = false, onConfirm }) {
    $("modalTitle").textContent = title;
    $("modalSubtitle").textContent = subtitle;
    $("modalSummary").textContent = summary;
    $("backupWarning").textContent = state.backupWarning;
    $("backupWarning").classList.toggle("hidden", !state.backupWarning);
    $("ackBackup").checked = false;
    $("ackRisk").checked = false;
    $("ackWbi").checked = false;
    $("ackWbiRow").classList.toggle("hidden", !requireWbiAck);
    $("btnModalConfirm").disabled = true;
    state.requireWbiAck = requireWbiAck;
    state.pendingConfirmAction = onConfirm;
    document.querySelector("main").inert = true;
    $("safetyModal").classList.remove("hidden");
    $("btnModalCancel").focus();
  }

  function closeSafetyModal() {
    document.querySelector("main").inert = false;
    $("safetyModal").classList.add("hidden");
    state.pendingConfirmAction = null;
  }

  function updateModalConfirmEnabled() {
    const ok =
      $("ackBackup").checked &&
      $("ackRisk").checked &&
      (!state.requireWbiAck || $("ackWbi").checked);
    $("btnModalConfirm").disabled = !ok;
  }

  function buildFlashParams(dryRun) {
    const mode = document.querySelector('input[name="flashMode"]:checked')?.value || "full";
    const params = {
      mode,
      expected_sha256: state.lastAudit?.sha256,
      base_sha256: mode === "diff" ? state.lastDiff?.base_sha256 : undefined,
      image_path: $("imagePathInput").value.trim(),
      diff_from: mode === "diff" ? $("diffBaseInput").value.trim() : "",
      chunk_kb: Number($("optChunkKb").value || 256),
      verify: $("optVerify").checked,
      dry_run: Boolean(dryRun),
      reset_progress: $("optResetProgress").checked,
      auto_reset_fuse: $("optAutoResetFuse").checked,
    };
    if (state.transport === "wifi") {
      params.ip = $("wifiIpInput").value.trim();
      params.port = Number($("wifiPortInput").value || 7777);
    }
    return params;
  }

  function connectSSE() {
    if (state.sse) {
      state.sse.close();
    }
    const es = new EventSource("/api/events");
    state.sse = es;
    let reconnecting = false;
    es.onopen = () => {
      setPill("pillSse", "led-ok", "已连接");
      if (reconnecting) refreshSystemStatus();
      reconnecting = false;
    };
    es.onerror = () => {
      setPill("pillSse", "led-warn", "重连中");
      reconnecting = true;
      state.statusVersion++;
      state.offline = null;
      if (state.pendingConfirmAction) closeSafetyModal();
      syncControls();
    };
    es.onmessage = (ev) => {
      try {
        const msg = JSON.parse(ev.data);
        if (msg.type === "snapshot") {
          const job = msg.active_job || msg.latest_job;
          if (!job && state.activeJobId) {
            state.activeJobId = null;
            state.lastJob = null;
            invalidateAudit();
            $("btnCancelJob").classList.add("hidden");
            $("jobStateChip").textContent = "状态未知";
            $("jobStateChip").className = "status-chip chip-err";
            $("jobMessage").textContent = "服务已重启，未找到原任务。请核对设备和断点后重新体检。";
          } else {
            renderJob(job);
            if (job?.logs?.length && job === state.lastJob) $("terminalLog").textContent = job.logs.join("\n");
          }
        } else if (msg.type === "job_update" && msg.job) {
          renderJob(msg.job);
        } else if (msg.type === "job_log" && msg.line) {
          appendLog(msg.line);
        }
      } catch {
        // Ignore malformed event frames
      }
    };
  }

  function bindEvents() {
    document.querySelectorAll(".t-tab").forEach((btn) => {
      btn.addEventListener("click", () => updateTransportUI(btn.dataset.transport));
    });

    document.querySelectorAll(".deck-tab").forEach((btn) => {
      btn.addEventListener("click", () => {
        const target = btn.dataset.deck;
        document.querySelectorAll(".deck-tab").forEach((b) => b.classList.toggle("active", b === btn));
        document.querySelectorAll(".deck-pane").forEach((p) => p.classList.toggle("active", p.id === `deck-${target}`));
      });
    });

    document.querySelectorAll('input[name="flashMode"]').forEach((r) => {
      r.addEventListener("change", () => {
        $("diffBaseGroup").classList.toggle("hidden", r.value !== "diff" || !r.checked);
        invalidateDiff();
      });
    });

    $("imagePathInput").addEventListener("input", () => {
      $("imageSelect").value = "";
      invalidateAudit();
    });
    $("imageSelect").addEventListener("change", () => {
      $("imagePathInput").value = $("imageSelect").value;
      if ($("imageSelect").value) runAudit();
      else invalidateAudit();
    });
    $("diffBaseSelect").addEventListener("change", () => {
      $("diffBaseInput").value = $("diffBaseSelect").value;
      invalidateDiff();
    });
    $("diffBaseInput").addEventListener("input", () => {
      $("diffBaseSelect").value = "";
      invalidateDiff();
    });
    $("optChunkKb").addEventListener("change", invalidateDiff);
    for (const id of ["wifiIpInput", "wifiPortInput"]) {
      $(id).addEventListener("input", () => { clearProbe(); syncControls(); });
    }

    $("btnRefreshSystem").addEventListener("click", refreshSystemStatus);
    $("btnRescanImages").addEventListener("click", scanLocalImages);
    $("btnAuditImage").addEventListener("click", runAudit);
    $("btnComputeDiff").addEventListener("click", runDiffPreview);
    $("btnProbeFastboot").addEventListener("click", () => probeDevice("fastboot"));
    $("btnProbeWifi").addEventListener("click", () => probeDevice("wifi"));
    $("btnProbeUsb").addEventListener("click", () => probeDevice("usb_jiritsu"));
    $("btnWifiScan").addEventListener("click", scanWifi);
    $("btnClearLogs").addEventListener("click", () => { $("terminalLog").textContent = "[控制台已清空]"; });

    $("btnPicoInject").addEventListener("click", () => {
      const port = $("picoPortSelect").value;
      const duration = Number($("picoDuration").value || 15);
      startJobDirect("pico_inject", "fastboot", { port, duration, record_gap: 0.002 });
    });

    $("btnUsbDoctor").addEventListener("click", () => startJobDirect("usb_doctor", "usb_jiritsu", {}));
    $("btnUsbResetFuse").addEventListener("click", () => startJobDirect("reset_fuse", "usb_jiritsu", {}));

    $("btnDeployWifiAgent").addEventListener("click", () => {
      const enablePreload = $("chkEnablePreload").checked;
      if (enablePreload) {
        openSafetyModal({
          title: "启用 /etc/ld.so.preload 安全确认",
          subtitle: "开机自启 Wi-Fi Agent (TCP 7777)",
          summary: "将向相机推送 tools/cam_agent/prebuilt/zve10_agent.so 并写入 /etc/ld.so.preload。\n注意：TCP 7777 无密码认证，仅建议在可信个人热点环境使用。",
          onConfirm: (ack) => startJobDirect("deploy_wifi_agent", "usb_jiritsu", { enable_preload: true }, ack),
        });
      } else {
        startJobDirect("deploy_wifi_agent", "usb_jiritsu", { enable_preload: false });
      }
    });

    $("btnDryRun").addEventListener("click", () => {
      const params = buildFlashParams(true);
      startJobDirect("flash", state.transport, params);
    });

    $("btnStartFlash").addEventListener("click", () => {
      const transport = state.transport;
      const params = buildFlashParams(false);
      if (!params.image_path) {
        appendLog("[!] 请先选择您自编译的目标镜像文件");
        return;
      }
      if (state.transport === "wifi" && !params.ip) {
        appendLog("[!] 请先填写或扫描相机 Wi-Fi IP 地址");
        return;
      }
      const modeText = params.diff_from ? `差量刷写 ${fmtBytes(state.lastDiff.changed_bytes)}（基准: ${params.diff_from}）` : "全量刷写 (300 MiB)";
      openSafetyModal({
        title: "硬件写入安全联锁确认",
        subtitle: `即将通过 [${state.transport.toUpperCase()}] 写入 nflasha15 (/usr)`,
        summary:
          `目标分区 : nflasha15 (/usr, 314,572,800 B)\n` +
          `受保护区 : nflasha5 (0x2C000 WBI1) / nflasha3 / nflasha7 [硬锁禁止写入]\n` +
          `写入通道 : ${state.transport}${params.ip ? ` (${params.ip}:${params.port})` : ""}\n` +
          `写入模式 : ${modeText}\n` +
          `镜像文件 : ${params.image_path}\n` +
          `SHA-256 : ${params.expected_sha256}\n` +
          `历史断点 : ${params.reset_progress ? "忽略" : "回读复核后使用"}\n` +
          `写后校验 : ${params.verify ? "开启" : "已关闭（不推荐）"}`,
        onConfirm: (ack) => startJobDirect("flash", transport, params, ack),
      });
    });

    $("btnCancelJob").addEventListener("click", async () => {
      const id = state.activeJobId;
      const job = state.lastJob;
      if (!id || job?.job_id !== id || job.cancel_requested) return;
      if (isWriteJob(job) && !window.confirm(
        `确认中止 ${job.kind} / ${job.transport}？\n已写入的数据不会回滚，分区可能不完整，相机可能无法启动。\n请保持供电和连接，等待任务停止。选择“取消”将继续执行。`
      )) return;
      $("btnCancelJob").disabled = true;
      try {
        const result = await api(`/api/jobs/${encodeURIComponent(id)}/cancel`, { method: "POST", body: {} });
        appendLog(result.cancelled ? `[*] 已请求中止 ${id}，等待安全停止，请勿断电` : `任务 ${id} 已结束`);
      } catch (err) {
        if (id === state.activeJobId && !state.lastJob.cancel_requested) $("btnCancelJob").disabled = false;
        appendLog(`[!] 取消任务失败: ${err.message}`);
      }
    });

    $("btnRunBackup").addEventListener("click", () => {
      const params = { include_wbi: $("chkBackupWbi").checked };
      if (state.transport === "wifi") {
        params.ip = $("wifiIpInput").value.trim();
        params.port = Number($("wifiPortInput").value || 7777);
      }
      startJobDirect("backup", state.transport, params);
    });

    $("btnRestoreFactory").addEventListener("click", () => {
      const factoryImage = $("factoryImgInput").value.trim();
      openSafetyModal({
        title: "恢复官方出厂 /usr 固件",
        subtitle: "通过有线 Fastboot 全量还原 nflasha15",
        summary: `目标镜像 : ${factoryImage || "firmware/backup/nflasha15.bin"}\n保护规则 : 跳过 nflasha5 (0x2C000 WBI1)，写后核验整个 nflasha15 的 SHA-256。\n校验通过后将尝试自动重启相机。`,
        onConfirm: (ack) =>
          startJobDirect("restore_factory", "fastboot", { factory_image: factoryImage, write_wbi: false, verify: true, fresh: true }, ack),
      });
    });

    $("btnRestoreWbi").addEventListener("click", () => {
      openSafetyModal({
        title: "高危操作 · 修复 nflasha5 WBI1 引导头",
        subtitle: "仅在相机插电池无反应 / 0x2C000 损坏时执行",
        summary: "将通过 Fastboot 向 nflasha5 (0x2C000) 写回原厂 512 字节 WBI1 头并回读核验，通过后尝试自动重启。\n请确保 firmware/backup/nflasha5.bin 为本机原厂备份！",
        requireWbiAck: true,
        onConfirm: (ack) => startJobDirect("restore_wbi", "fastboot", {}, ack),
      });
    });

    $("btnExtractLogs").addEventListener("click", () => {
      const tr = state.transport === "wifi" ? "wifi" : "fastboot";
      const params = tr === "wifi" ? { ip: $("wifiIpInput").value.trim(), port: Number($("wifiPortInput").value || 7777) } : {};
      startJobDirect("extract_logs", tr, params);
    });

    $("btnWifiReboot").addEventListener("click", () => {
      const ip = $("wifiIpInput").value.trim();
      const port = Number($("wifiPortInput").value || 7777);
      startJobDirect("reboot_camera", "wifi", { ip, port });
    });

    ["ackBackup", "ackRisk", "ackWbi"].forEach((id) => {
      $(id).addEventListener("change", updateModalConfirmEnabled);
    });
    $("btnModalCancel").addEventListener("click", closeSafetyModal);
    document.addEventListener("keydown", (ev) => {
      if (ev.key === "Escape" && state.pendingConfirmAction) closeSafetyModal();
    });
    $("btnModalConfirm").addEventListener("click", () => {
      const fn = state.pendingConfirmAction;
      const ack = {
        has_backup: $("ackBackup").checked,
        understands_risk: $("ackRisk").checked,
        confirm_wbi_write: $("ackWbi").checked,
      };
      closeSafetyModal();
      if (fn) fn(ack);
    });

    document.querySelectorAll(".btn-copy").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const target = $(btn.dataset.copy);
        if (!target) return;
        try {
          await navigator.clipboard.writeText(target.textContent);
          const old = btn.textContent;
          btn.textContent = "已复制";
          setTimeout(() => { btn.textContent = old; }, 1200);
        } catch {
          appendLog("[!] 剪贴板复制失败，请手动选中复制");
        }
      });
    });
  }

  initBlockMap(300);
  bindEvents();
  updateTransportUI("fastboot");
  refreshSystemStatus();
  scanLocalImages();
  connectSSE();
  // 事件流断开时继续查询已提交的任务，直至收到终态；不自动重发写入请求。
  setInterval(async () => {
    if (!state.activeJobId || state.sse?.readyState === EventSource.OPEN) return;
    try {
      const res = await api(`/api/jobs/${encodeURIComponent(state.activeJobId)}`);
      renderJob(res.job);
    } catch { /* SSE 恢复时会收到最新快照 */ }
  }, 2500);
})();
