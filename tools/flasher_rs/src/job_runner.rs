//! 单任务互斥后台执行引擎，保证任何时刻最多只有一个硬件/预演任务运行。

use crate::models::{JobSnapshot, JobState};
use crate::transports::ProgressSink;
use chrono::Local;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

pub struct JobRunner {
    snapshot: Arc<Mutex<JobSnapshot>>,
    cancel: Arc<AtomicBool>,
}

impl Default for JobRunner {
    fn default() -> Self {
        Self::new()
    }
}

impl JobRunner {
    pub fn new() -> Self {
        Self {
            snapshot: Arc::new(Mutex::new(JobSnapshot::default())),
            cancel: Arc::new(AtomicBool::new(false)),
        }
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
