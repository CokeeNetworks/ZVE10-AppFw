//! 单任务互斥后台执行引擎，保证任何时刻最多只有一个硬件/预演任务运行。

use crate::models::{JobSnapshot, JobState};
use crate::transports::ProgressSink;
use chrono::Local;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

const MAX_HISTORY_LINES: usize = 5000;

pub struct JobRunner {
    snapshot: Arc<Mutex<JobSnapshot>>,
    history: Arc<Mutex<Vec<String>>>,
    cancel: Arc<AtomicBool>,
}

impl Default for JobRunner {
    fn default() -> Self {
        Self::new()
    }
}

impl JobRunner {
    pub fn new() -> Self {
        let now = Local::now().format("%Y-%m-%d %H:%M:%S");
        Self {
            snapshot: Arc::new(Mutex::new(JobSnapshot::default())),
            history: Arc::new(Mutex::new(vec![format!(
                "[{now}] [APP] Astra Flasher 会话启动"
            )])),
            cancel: Arc::new(AtomicBool::new(false)),
        }
    }

    pub fn append_app_log(&self, line: impl Into<String>) {
        let ts = Local::now().format("%H:%M:%S");
        if let Ok(mut hist) = self.history.lock() {
            hist.push(format!("[{ts}] [APP] {}", line.into()));
            if hist.len() > MAX_HISTORY_LINES {
                let drop_n = hist.len() - MAX_HISTORY_LINES;
                hist.drain(0..drop_n);
            }
        }
    }

    /// 导出软件启动以来的完整会话日志（包含历史任务日志与当前实时任务日志）。
    pub fn export_session_log(&self) -> String {
        let mut lines = self
            .history
            .lock()
            .map(|h| h.clone())
            .unwrap_or_default();
        let snap = self.snapshot();
        if !snap.kind.is_empty() || !snap.logs.is_empty() {
            lines.push(format!(
                "=== 当前任务 {} ({} / {}, dry_run={}, state={:?}) ===",
                snap.job_id, snap.kind, snap.transport, snap.dry_run, snap.state
            ));
            lines.extend(snap.logs);
            if !snap.summary_lines.is_empty() {
                lines.push("--- 任务摘要 ---".into());
                lines.extend(snap.summary_lines);
            }
            if let Some(err) = snap.error {
                lines.push(format!("--- 任务错误: {err} ---"));
            }
        }
        lines.join("\n") + "\n"
    }

    pub fn snapshot(&self) -> JobSnapshot {
        self.snapshot
            .lock()
            .map(|g| g.clone())
            .unwrap_or_default()
    }

    pub fn is_running(&self) -> bool {
        self.snapshot
            .lock()
            .map(|g| g.state == JobState::Running)
            .unwrap_or(false)
    }

    pub fn request_cancel(&self) -> bool {
        if !self.is_running() {
            return false;
        }
        self.cancel.store(true, Ordering::SeqCst);
        if let Ok(mut guard) = self.snapshot.lock() {
            guard.cancel_requested = true;
            guard.logs.push(format!(
                "[{}] [!] 已发送中止请求，等待当前原子步骤安全结束...",
                Local::now().format("%H:%M:%S")
            ));
        }
        true
    }

    pub fn start<F>(&self, kind: &str, transport: &str, dry_run: bool, task: F) -> Result<(), String>
    where
        F: FnOnce(ProgressSink) -> Result<Vec<String>, String> + Send + 'static,
    {
        {
            let mut guard = self
                .snapshot
                .lock()
                .map_err(|_| "任务状态锁异常".to_string())?;
            if guard.state == JobState::Running {
                return Err("当前已有任务正在执行，请等待完成或中止后再发起新操作".into());
            }
            // 将上一个任务日志归档到会话历史，确保导出时完整保留软件日志
            if (!guard.kind.is_empty() || !guard.logs.is_empty())
                && guard.state != JobState::Idle
            {
                if let Ok(mut hist) = self.history.lock() {
                    hist.push(format!(
                        "=== 历史任务 {} ({} / {}, dry_run={}, state={:?}) ===",
                        guard.job_id, guard.kind, guard.transport, guard.dry_run, guard.state
                    ));
                    hist.extend(guard.logs.iter().cloned());
                    if !guard.summary_lines.is_empty() {
                        hist.push("--- 任务摘要 ---".into());
                        hist.extend(guard.summary_lines.iter().cloned());
                    }
                    if let Some(err) = &guard.error {
                        hist.push(format!("--- 任务错误: {err} ---"));
                    }
                    if hist.len() > MAX_HISTORY_LINES {
                        let drop_n = hist.len() - MAX_HISTORY_LINES;
                        hist.drain(0..drop_n);
                    }
                }
            }
            self.cancel.store(false, Ordering::SeqCst);
            *guard = JobSnapshot {
                job_id: format!("job-{}", Local::now().format("%H%M%S")),
                kind: kind.into(),
                transport: transport.into(),
                dry_run,
                state: JobState::Running,
                cancel_requested: false,
                phase: "starting".into(),
                message: "任务初始化中...".into(),
                ..Default::default()
            };
        }

        let sink = ProgressSink::new(Arc::clone(&self.snapshot), Arc::clone(&self.cancel));
        std::thread::spawn(move || {
            let outcome = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| task(sink.clone())));
            match outcome {
                Ok(Ok(summary)) => sink.finish_ok("操作完成", summary),
                Ok(Err(err)) => sink.finish_err(err),
                Err(_) => sink.finish_err("后台任务发生未预期异常（已安全捕获）".into()),
            }
        });
        Ok(())
    }
}
