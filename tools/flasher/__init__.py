"""ZV-E10 Astra Flasher — 本地镜像体检与刷写工具。

本包只依赖 Python 3.10+ 标准库；``usb`` / ``serial`` / ``libusb_package``
等可选依赖全部延迟导入，因此在没有 USB 驱动、没有相机的机器上也可以安全地
导入本包（离线镜像审计、Wi-Fi 引擎、任务管理器均可用）。

对外暴露的模块：

* :mod:`tools.flasher.safety`      —— 铁律安全护栏（唯一写 nflasha15 的入口校验）
* :mod:`tools.flasher.models`      —— 冻结的数据模型（SPEC §2）
* :mod:`tools.flasher.image_audit` —— 本地镜像扫描 / ext2 审计 / 差分预览
* :mod:`tools.flasher.job_manager` —— 单硬件任务互斥 + SSE 进度事件
* :mod:`tools.flasher.transports`  —— fastboot / usb_jiritsu / wifi 三种传输

``app.py`` 启动 ``server.py`` 中的本机 HTTP 服务，默认为离线模式。
"""

from __future__ import annotations

__version__ = "1.0.0"

__all__ = [
    # safety
    "SafetyViolationError",
    "EXPECTED_A15_SIZE",
    "SPARSE_BLK",
    "PARTITION_A15_START_LBA",
    "FORBIDDEN_SECTOR_WBI",
    "FORBIDDEN_PARTITIONS",
    "ALLOWED_WIFI_FLASH_DEVICES",
    "STOCK_LIBOBJ_SHA256",
    "FACTORY_A15_SHA256_SET",
    "assert_partition_writable",
    "assert_wifi_target_device",
    "assert_valid_image_size",
    "validate_safety_ack",
    # models
    "SuperblockInfo",
    "WbiStatus",
    "ImageFileCheck",
    "ImageAuditResult",
    "DiffPreviewResult",
    "DeviceProbeResult",
    "JobStatus",
    # image audit
    "parse_ext2_superblock",
    "scan_local_images",
    "extract_zip_image_if_needed",
    "audit_image",
    "compute_diff_preview",
    # job manager
    "JobConflictError",
    "JobCancelled",
    "ProgressReporter",
    "JobManager",
]

# name -> (module suffix, attribute) —— 全部按需导入，保持 `import tools.flasher` 轻量。
_LAZY_EXPORTS = {
    "SafetyViolationError": ("safety", "SafetyViolationError"),
    "EXPECTED_A15_SIZE": ("safety", "EXPECTED_A15_SIZE"),
    "SPARSE_BLK": ("safety", "SPARSE_BLK"),
    "PARTITION_A15_START_LBA": ("safety", "PARTITION_A15_START_LBA"),
    "FORBIDDEN_SECTOR_WBI": ("safety", "FORBIDDEN_SECTOR_WBI"),
    "FORBIDDEN_PARTITIONS": ("safety", "FORBIDDEN_PARTITIONS"),
    "ALLOWED_WIFI_FLASH_DEVICES": ("safety", "ALLOWED_WIFI_FLASH_DEVICES"),
    "STOCK_LIBOBJ_SHA256": ("safety", "STOCK_LIBOBJ_SHA256"),
    "FACTORY_A15_SHA256_SET": ("safety", "FACTORY_A15_SHA256_SET"),
    "assert_partition_writable": ("safety", "assert_partition_writable"),
    "assert_wifi_target_device": ("safety", "assert_wifi_target_device"),
    "assert_valid_image_size": ("safety", "assert_valid_image_size"),
    "validate_safety_ack": ("safety", "validate_safety_ack"),
    "SuperblockInfo": ("models", "SuperblockInfo"),
    "WbiStatus": ("models", "WbiStatus"),
    "ImageFileCheck": ("models", "ImageFileCheck"),
    "ImageAuditResult": ("models", "ImageAuditResult"),
    "DiffPreviewResult": ("models", "DiffPreviewResult"),
    "DeviceProbeResult": ("models", "DeviceProbeResult"),
    "JobStatus": ("models", "JobStatus"),
    "parse_ext2_superblock": ("image_audit", "parse_ext2_superblock"),
    "scan_local_images": ("image_audit", "scan_local_images"),
    "extract_zip_image_if_needed": ("image_audit", "extract_zip_image_if_needed"),
    "audit_image": ("image_audit", "audit_image"),
    "compute_diff_preview": ("image_audit", "compute_diff_preview"),
    "JobConflictError": ("job_manager", "JobConflictError"),
    "JobCancelled": ("job_manager", "JobCancelled"),
    "ProgressReporter": ("job_manager", "ProgressReporter"),
    "JobManager": ("job_manager", "JobManager"),
}


def __getattr__(name: str):  # pragma: no cover - 便捷再导出
    target = _LAZY_EXPORTS.get(name)
    if target is None:
        raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
    module_name, attribute = target
    import importlib

    try:
        module = importlib.import_module(f".{module_name}", __name__)
    except ImportError:
        module = importlib.import_module(module_name)
    value = getattr(module, attribute)
    globals()[name] = value
    return value


def __dir__():  # pragma: no cover - 便于 REPL 补全
    return sorted(set(__all__) | set(globals()))
