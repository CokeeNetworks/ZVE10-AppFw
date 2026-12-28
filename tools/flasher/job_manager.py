"""任务管理器：单硬件任务互斥 + 后台线程 + SSE 订阅（SPEC §2 / §4）。

设计要点：

* 同一时刻**只允许一个**硬件任务（刷写 / 备份 / 恢复 / 注入 …）。第二个任务
  在 :meth:`JobManager.start_job` 就会被 :class:`JobConflictError` 拒绝，避免两条
  传输同时抢 USB / Wi-Fi。
* 任务在独立的非守护线程中运行，runner 签名
  ``runner(reporter, cancel_event) -> dict``。
* 进度 / 日志通过 ``queue.Queue`` 广播，事件格式与 Track B 约定一致::

      {"type": "job_update", "job": {...JobStatus.to_dict()...}}
      {"type": "job_log",    "job_id": "...", "line": "..."}

* 取消通过 ``threading.Event`` 协作完成；runner 应当周期性检查
  ``reporter.cancelled`` 或直接调用 ``reporter.check_cancelled()``。
"""

from __future__ import annotations

import copy
import queue
import threading
import time
import traceback
import uuid

try:  # pragma: no cover - 正常包导入
    from . import models
except ImportError:  # pragma: no cover - tools/flasher 直接进 sys.path 时
    import models  # type: ignore


class JobConflictError(RuntimeError):
    """已有硬件任务在运行，拒绝并发启动。"""


class JobCancelled(RuntimeError):
    """runner 检测到取消事件后主动抛出（JobManager 会记录为 cancelled）。"""


class ProgressReporter:
    """传给 runner 的受控进度句柄。"""

    def __init__(self, manager: "JobManager", job_id: str, cancel_event: threading.Event):
        self._manager = manager
        self.job_id = job_id
        self.cancel_event = cancel_event

    # -- 取消 ---------------------------------------------------------------
    @property
    def cancelled(self) -> bool:
        return self.cancel_event.is_set()

    def check_cancelled(self) -> None:
        if self.cancel_event.is_set():
            raise JobCancelled("任务已取消")

    # -- 进度 ---------------------------------------------------------------
    def update(
        self,
        *,
        phase: str | None = None,
        message: str | None = None,
        progress_pct: float | None = None,
        done_units: int | None = None,
        total_units: int | None = None,
        bytes_done: int | None = None,
        bytes_total: int | None = None,
        speed_mbps: float | None = None,
        eta_sec: float | None = None,
        block_states: list[int] | None = None,
    ) -> None:
        self._manager._apply_progress(
            self.job_id,
            {
                "phase": phase,
                "message": message,
                "progress_pct": progress_pct,
                "done_units": done_units,
                "total_units": total_units,
                "bytes_done": bytes_done,
                "bytes_total": bytes_total,
                "speed_mbps": speed_mbps,
                "eta_sec": eta_sec,
                "block_states": block_states,
            },
        )

    def log(self, line: str) -> None:
        self._manager._append_log(self.job_id, line)


class JobManager:
    """线程安全的任务注册表（进程内单例即可）。"""

    def __init__(self, *, max_logs: int = 400, history_limit: int = 100):
        self._lock = threading.RLock()
        self._jobs: dict[str, models.JobStatus] = {}
        self._cancel_events: dict[str, threading.Event] = {}
        self._threads: dict[str, threading.Thread] = {}
        self._subscribers: list[queue.Queue] = []
        self._active_job_id: str | None = None
        self._max_logs = max(10, int(max_logs))
        self._history_limit = max(1, int(history_limit))

    # ------------------------------------------------------------------
    # 查询
    # ------------------------------------------------------------------
    def active_job(self) -> models.JobStatus | None:
        """当前正在进行（queued/running）的硬件任务；没有则返回 ``None``。"""

        with self._lock:
            job_id = self._active_job_id
            if job_id is None:
                return None
            job = self._jobs.get(job_id)
            if job is None or job.state not in models.ACTIVE_JOB_STATES:
                self._active_job_id = None
                return None
            return copy.deepcopy(job)

    def get_job(self, job_id: str) -> models.JobStatus | None:
        with self._lock:
            job = self._jobs.get(job_id)
            return copy.deepcopy(job) if job is not None else None

    def list_jobs(self, limit: int = 20) -> list[dict]:
        """最近的 ``limit`` 个任务，按启动时间倒序。"""

        try:
            count = max(0, int(limit))
        except (TypeError, ValueError):
            count = 20
        with self._lock:
            jobs = sorted(
                self._jobs.values(),
                key=lambda job: (job.started_at, job.job_id),
                reverse=True,
            )[:count]
            return [copy.deepcopy(job).to_dict() for job in jobs]

    # ------------------------------------------------------------------
    # 启动 / 取消
    # ------------------------------------------------------------------
    def start_job(self, kind: str, transport: str, runner, *, dry_run: bool = False) -> models.JobStatus:
        """启动一个硬件任务；已有任务运行时抛 :class:`JobConflictError`。"""

        kind = (kind or "").strip()
        transport = (transport or "").strip()
        if not kind:
            raise ValueError("kind 不能为空")
        if not transport:
            raise ValueError("transport 不能为空")
        if not callable(runner):
            raise TypeError("runner 必须是可调用对象 runner(reporter, cancel_event)")

        with self._lock:
            current = self._active_job_locked()
            if current is not None:
                raise JobConflictError(
                    f"已有硬件任务运行中: {current.kind}/{current.transport} "
                    f"({current.job_id})，请等待完成或先取消"
                )

            now = time.time()
            job_id = uuid.uuid4().hex[:12]
            job = models.JobStatus(
                job_id=job_id,
                kind=kind,
                transport=transport,
                dry_run=dry_run,
                state="queued",
                phase="排队中",
                message="等待启动",
                started_at=now,
                updated_at=now,
            )
            self._jobs[job_id] = job
            cancel_event = threading.Event()
            self._cancel_events[job_id] = cancel_event
            self._active_job_id = job_id
            thread = threading.Thread(
                target=self._run_job,
                args=(job_id, runner, cancel_event),
                name=f"flasher-{kind}-{job_id[:6]}",
                # 关闭窗口或停止 HTTP 服务时，不能把写到一半的分片连同线程直接丢弃。
                daemon=False,
            )
            self._threads[job_id] = thread
            snapshot = copy.deepcopy(job)

            self._publish({"type": "job_update", "job": snapshot.to_dict()})
            thread.start()
        return snapshot

    def cancel_job(self, job_id: str) -> bool:
        """请求取消；只有仍在运行（queued/running）的任务返回 ``True``。"""

        with self._lock:
            job = self._jobs.get(job_id)
            if job is None or job.state not in models.ACTIVE_JOB_STATES:
                return False
            cancel_event = self._cancel_events.get(job_id)
            if cancel_event is None:
                return False
            if job.cancel_requested:
                return True
            job.cancel_requested = True
            cancel_event.set()
            job.message = "已请求取消，等待安全停机"
            job.updated_at = time.time()
            snapshot = copy.deepcopy(job).to_dict()

        self._append_log(job_id, "收到取消请求（cancel_event 已置位）")
        self._publish({"type": "job_update", "job": snapshot})
        return True

    def wait_job(self, job_id: str, timeout: float | None = None) -> models.JobStatus | None:
        """阻塞等待任务线程结束（测试 / 优雅退出用），返回最终状态。"""

        with self._lock:
            thread = self._threads.get(job_id)
        if thread is not None and thread is not threading.current_thread():
            thread.join(timeout)
        return self.get_job(job_id)

    def shutdown(self, timeout: float = 5.0) -> None:
        """取消所有运行中任务并等待线程退出（服务关闭钩子）。"""

        with self._lock:
            active_ids = list(self._cancel_events.keys())
        for job_id in active_ids:
            self.cancel_job(job_id)
        deadline = time.monotonic() + max(0.0, timeout)
        for job_id in active_ids:
            remaining = max(0.0, deadline - time.monotonic())
            self.wait_job(job_id, remaining)
        with self._lock:
            self._subscribers.clear()

    # ------------------------------------------------------------------
    # SSE 订阅
    # ------------------------------------------------------------------
    def subscribe(self) -> queue.Queue:
        q: queue.Queue = queue.Queue(maxsize=4096)
        with self._lock:
            self._subscribers.append(q)
        return q

    def unsubscribe(self, q: queue.Queue) -> None:
        with self._lock:
            try:
                self._subscribers.remove(q)
            except ValueError:
                pass

    # ------------------------------------------------------------------
    # 内部
    # ------------------------------------------------------------------
    def _active_job_locked(self) -> models.JobStatus | None:
        job_id = self._active_job_id
        if job_id is None:
            return None
        job = self._jobs.get(job_id)
        if job is None or job.state not in models.ACTIVE_JOB_STATES:
            self._active_job_id = None
            return None
        return job

    def _run_job(self, job_id: str, runner, cancel_event: threading.Event) -> None:
        reporter = ProgressReporter(self, job_id, cancel_event)
        self._mark_running(job_id)
        result: dict | None = None
        error: str | None = None
        cancelled = False
        try:
            reporter.check_cancelled()
            outcome = runner(reporter, cancel_event)
            if isinstance(outcome, dict):
                result = outcome
            elif outcome is not None:
                result = {"value": outcome}
        except JobCancelled as exc:
            cancelled = True
            self._append_log(job_id, f"任务取消: {exc}")
        except (Exception, SystemExit) as exc:  # 旧版命令行工具可能用 sys.exit 报错。
            error = f"{type(exc).__name__}: {exc}"
            self._append_log(job_id, traceback.format_exc().rstrip())
        finally:
            try:
                self._finish(
                    job_id,
                    result=result,
                    error=error,
                    # 仅实际停在取消检查点的任务算已取消。迟到的请求不能抹掉成功结果。
                    cancelled=cancelled,
                )
            except Exception:  # pragma: no cover - 收尾不允许炸线程
                pass

    def _mark_running(self, job_id: str) -> None:
        with self._lock:
            job = self._jobs.get(job_id)
            if job is None:
                return
            now = time.time()
            job.state = "running"
            job.phase = job.phase or "启动"
            job.message = "任务启动"
            job.updated_at = now
            snapshot = copy.deepcopy(job).to_dict()
        self._publish({"type": "job_update", "job": snapshot})

    def _apply_progress(self, job_id: str, patch: dict) -> None:
        event = None
        with self._lock:
            job = self._jobs.get(job_id)
            if job is None:
                return
            now = time.time()
            for key, value in patch.items():
                if value is None:
                    continue
                if key == "block_states":
                    job.block_states = models.downsample_block_states(value)
                    continue
                if not hasattr(job, key):
                    continue
                setattr(job, key, value)
            job.updated_at = now

            if job.bytes_total > 0 and job.bytes_done > 0:
                pct = 100.0 * job.bytes_done / job.bytes_total
                job.progress_pct = max(job.progress_pct, min(100.0, pct))
            elif job.total_units > 0 and job.done_units > 0:
                pct = 100.0 * job.done_units / job.total_units
                job.progress_pct = max(job.progress_pct, min(100.0, pct))

            elapsed = max(1e-6, now - (job.started_at or now))
            if patch.get("speed_mbps") is None and job.bytes_done > 0:
                job.speed_mbps = (job.bytes_done / (1024.0 * 1024.0)) / elapsed
            if (
                patch.get("eta_sec") is None
                and job.speed_mbps > 0
                and job.bytes_total > job.bytes_done
            ):
                remaining = job.bytes_total - job.bytes_done
                job.eta_sec = remaining / (job.speed_mbps * 1024.0 * 1024.0)

            job.progress_pct = round(min(job.progress_pct, 99.99 if job.state == "running" else 100.0), 2)
            job.speed_mbps = round(float(job.speed_mbps), 3)
            job.eta_sec = round(float(job.eta_sec), 1)
            snapshot = copy.deepcopy(job)
        event = {"type": "job_update", "job": snapshot.to_dict()}
        self._publish(event)

    def _append_log(self, job_id: str, line: str) -> None:
        text = str(line).rstrip("\r\n")
        with self._lock:
            job = self._jobs.get(job_id)
            if job is None:
                return
            job.logs.append(text)
            if len(job.logs) > self._max_logs:
                del job.logs[: len(job.logs) - self._max_logs]
            job.updated_at = time.time()
        self._publish({"type": "job_log", "job_id": job_id, "line": text})

    def _finish(
        self,
        job_id: str,
        *,
        result: dict | None,
        error: str | None,
        cancelled: bool,
    ) -> None:
        with self._lock:
            job = self._jobs.get(job_id)
            if job is None:
                return
            now = time.time()
            if cancelled and error is None:
                job.state = "cancelled"
                job.message = "已取消"
            elif error is not None:
                job.state = "failed"
                job.error = error
                job.message = f"失败: {error}"
            else:
                job.state = "succeeded"
                job.result = result if isinstance(result, dict) else {"value": result}
                job.message = "任务已完成，中止请求未生效" if job.cancel_requested else "完成"
                job.progress_pct = 100.0
            job.eta_sec = 0.0
            job.finished_at = now
            job.updated_at = now
            if job.progress_pct > 100.0:
                job.progress_pct = 100.0
            if self._active_job_id == job_id:
                self._active_job_id = None
            self._cancel_events.pop(job_id, None)
            snapshot = copy.deepcopy(job).to_dict()

        self._prune_history_locked()
        self._publish({"type": "job_update", "job": snapshot})

    def _prune_history_locked(self) -> None:
        with self._lock:
            if len(self._jobs) <= self._history_limit:
                return
            finished = [
                job for job in self._jobs.values() if job.state in models.FINAL_JOB_STATES
            ]
            finished.sort(key=lambda job: job.started_at)
            overflow = len(self._jobs) - self._history_limit
            for job in finished[:overflow]:
                self._jobs.pop(job.job_id, None)
                self._threads.pop(job.job_id, None)

    def _publish(self, event: dict) -> None:
        with self._lock:
            subscribers = list(self._subscribers)
        for q in subscribers:
            try:
                q.put_nowait(event)
            except queue.Full:
                # 慢客户端可以略过中间帧，但必须能收到最新状态（尤其是终态）。
                try:
                    q.get_nowait()
                except queue.Empty:
                    pass
                try:
                    q.put_nowait(event)
                except queue.Full:
                    pass
