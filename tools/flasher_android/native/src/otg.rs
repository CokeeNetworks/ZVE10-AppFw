use std::collections::VecDeque;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

/// Android `UsbDeviceConnection.bulkTransfer` 经 usbfs 单次传输上限通常为 16 KiB，
/// 且部分内核可能返回部分写入字节数；因此写入必须按 16 KiB 分块并循环续写。
pub const USB_BULK_CHUNK: usize = 16 * 1024;
const USB_MAX_READ_REQ: usize = 8 * 1024 * 1024;

pub const REOPEN_NEED_PERMISSION: i32 = -2;
pub const REOPEN_FALLBACK_HID: i32 = -3;

#[cfg(target_os = "android")]
extern "C" {
    fn android_usb(read: i32, data: *mut u8, len: i32, timeout: i32) -> i32;
    fn android_usb_ctrl(
        req_type: i32,
        req: i32,
        val: i32,
        idx: i32,
        data: *mut u8,
        len: i32,
        timeout: i32,
    ) -> i32;
    fn android_usb_pid() -> i32;
    fn android_usb_reopen_svc(timeout_ms: i32) -> i32;
}

fn remaining_timeout_ms(deadline: Instant) -> Result<i32, String> {
    let now = Instant::now();
    if now >= deadline {
        return Err("USB 传输超时，请检查 OTG 连接、数据线和相机供电".into());
    }
    let ms = deadline.saturating_duration_since(now).as_millis();
    Ok(ms.clamp(1, 60_000) as i32)
}

pub(crate) fn write_with<F>(
    data: &[u8],
    timeout: Duration,
    cancel: Option<&AtomicBool>,
    mut xfer: F,
) -> Result<(), String>
where
    F: FnMut(&[u8], i32) -> i32,
{
    if data.is_empty() {
        return Ok(());
    }
    let deadline = Instant::now() + timeout;
    let mut offset = 0usize;
    while offset < data.len() {
        if cancel.is_some_and(|flag| flag.load(Ordering::SeqCst)) {
            return Err("CANCELLED: USB 操作中止，未自动回滚".into());
        }
        let step_ms = remaining_timeout_ms(deadline)?;
        let end = (offset + USB_BULK_CHUNK).min(data.len());
        let chunk = &data[offset..end];
        let want = i32::try_from(chunk.len()).map_err(|_| "USB 数据过长")?;
        let n = xfer(chunk, step_ms);
        if n <= 0 || n > want {
            if cancel.is_some_and(|flag| flag.load(Ordering::SeqCst)) {
                return Err("CANCELLED: USB 操作中止，未自动回滚".into());
            }
            return Err(format!(
                "USB 写入未完成 ({}/{}, 本次 {n}/{want})。请检查 OTG 连接、权限和相机供电",
                offset,
                data.len()
            ));
        }
        offset += n as usize;
    }
    Ok(())
}

pub(crate) fn read_with<F>(
    len: usize,
    timeout: Duration,
    cancel: Option<&AtomicBool>,
    mut xfer: F,
) -> Result<Vec<u8>, String>
where
    F: FnMut(&mut [u8], i32) -> i32,
{
    if len == 0 {
        return Ok(Vec::new());
    }
    if len > USB_MAX_READ_REQ {
        return Err("USB 请求过大".into());
    }
    if cancel.is_some_and(|flag| flag.load(Ordering::SeqCst)) {
        return Err("CANCELLED: USB 操作中止，未自动回滚".into());
    }
    let cap = len.min(USB_BULK_CHUNK);
    let want = i32::try_from(cap).map_err(|_| "USB 数据过长")?;
    let step_ms = timeout.as_millis().clamp(1, 60_000) as i32;
    let mut data = vec![0u8; cap];
    let n = xfer(&mut data, step_ms);
    if n < 0 || n > want {
        if cancel.is_some_and(|flag| flag.load(Ordering::SeqCst)) {
            return Err("CANCELLED: USB 操作中止，未自动回滚".into());
        }
        return Err(format!(
            "USB 读取未完成 ({n}/{want})。请检查 OTG 连接、权限和相机供电"
        ));
    }
    data.truncate(n as usize);
    Ok(data)
}

#[cfg(target_os = "android")]
pub fn write(data: &[u8], timeout: Duration, cancel: Option<&AtomicBool>) -> Result<(), String> {
    write_with(data, timeout, cancel, |chunk, ms| {
        // JNI keeps the connection alive on this same worker thread until the synchronous call returns.
        unsafe { android_usb(0, chunk.as_ptr() as *mut u8, chunk.len() as i32, ms) }
    })
}

#[cfg(target_os = "android")]
pub fn read(len: usize, timeout: Duration, cancel: Option<&AtomicBool>) -> Result<Vec<u8>, String> {
    read_with(len, timeout, cancel, |buf, ms| unsafe {
        android_usb(1, buf.as_mut_ptr(), buf.len() as i32, ms)
    })
}

#[cfg(target_os = "android")]
pub fn control_out(
    req_type: u8,
    request: u8,
    value: u16,
    index: u16,
    data: &[u8],
    timeout: Duration,
    cancel: Option<&AtomicBool>,
) -> Result<(), String> {
    if cancel.is_some_and(|flag| flag.load(Ordering::SeqCst)) {
        return Err("CANCELLED: USB 操作中止，未自动回滚".into());
    }
    let ms = timeout.as_millis().clamp(1, 60_000) as i32;
    let ptr = if data.is_empty() {
        std::ptr::null_mut()
    } else {
        data.as_ptr() as *mut u8
    };
    let rc = unsafe {
        android_usb_ctrl(
            req_type as i32,
            request as i32,
            value as i32,
            index as i32,
            ptr,
            data.len() as i32,
            ms,
        )
    };
    if rc < 0 {
        return Err(format!("Android USB 控制传输失败 (req=0x{request:02X}, rc={rc})"));
    }
    Ok(())
}

#[cfg(target_os = "android")]
pub fn product_id() -> Result<u16, String> {
    let pid = unsafe { android_usb_pid() };
    if pid < 0 || pid > 0xFFFF {
        return Err("未绑定有效的 Android USB 设备".into());
    }
    Ok(pid as u16)
}

#[cfg(target_os = "android")]
pub fn reopen_sony_svc(timeout: Duration) -> Result<u16, String> {
    let ms = timeout.as_millis().clamp(1000, 60_000) as i32;
    let rc = unsafe { android_usb_reopen_svc(ms) };
    if rc == REOPEN_NEED_PERMISSION {
        return Err("NEED_SVC_PERMISSION: 相机已切换至服务模式 (054C:0336)，请在弹出窗口中授予 USB 权限后自动继续".into());
    }
    if rc == REOPEN_FALLBACK_HID {
        return Err("相机切换服务模式后回退为 054C:0994 (HID)，请拔插 OTG 数据线并重启相机后重试".into());
    }
    if rc <= 0 || rc > 0xFFFF {
        return Err("MSC 认证完成但等待服务模式 054C:0336 超时，请确认 OTG 线并重试".into());
    }
    Ok(rc as u16)
}

/// 基于 USB Bulk IN/OUT 的带字节缓冲 CDC-ACM 串口流（用于 Pico `zve10_uart_od 15` 注入），
/// 自动处理 USB 包粘包与拆包，严格按字节边界满足 `read_exact`。
pub struct BufferedCdcStream<W, R> {
    rx_buf: VecDeque<u8>,
    timeout: Duration,
    cancel: Option<Arc<AtomicBool>>,
    writer: W,
    reader: R,
}

impl<W, R> BufferedCdcStream<W, R>
where
    W: FnMut(&[u8], Duration, Option<&AtomicBool>) -> Result<(), String>,
    R: FnMut(usize, Duration, Option<&AtomicBool>) -> Result<Vec<u8>, String>,
{
    pub fn new(timeout: Duration, cancel: Option<Arc<AtomicBool>>, writer: W, reader: R) -> Self {
        Self {
            rx_buf: VecDeque::with_capacity(4096),
            timeout,
            cancel,
            writer,
            reader,
        }
    }

    pub fn write_all(&mut self, data: &[u8]) -> Result<(), String> {
        (self.writer)(data, self.timeout, self.cancel.as_deref())
    }

    pub fn read_exact(&mut self, out: &mut [u8]) -> Result<(), String> {
        let deadline = Instant::now() + self.timeout;
        let mut filled = 0usize;
        while filled < out.len() {
            while filled < out.len() {
                let Some(b) = self.rx_buf.pop_front() else {
                    break;
                };
                out[filled] = b;
                filled += 1;
            }
            if filled == out.len() {
                break;
            }
            if self.cancel.as_ref().is_some_and(|c| c.load(Ordering::SeqCst)) {
                return Err("CANCELLED: Pico 串口读取已中止".into());
            }
            let remain = deadline.saturating_duration_since(Instant::now());
            if remain.is_zero() {
                return Err(format!("Pico USB 串口读取超时 ({}/{})", filled, out.len()));
            }
            let chunk = (self.reader)(512, remain.min(Duration::from_millis(500)), self.cancel.as_deref())?;
            if !chunk.is_empty() {
                self.rx_buf.extend(chunk);
            }
        }
        Ok(())
    }
}

#[cfg(target_os = "android")]
pub fn open_android_cdc(
    timeout: Duration,
    cancel: Option<Arc<AtomicBool>>,
) -> BufferedCdcStream<
    impl FnMut(&[u8], Duration, Option<&AtomicBool>) -> Result<(), String>,
    impl FnMut(usize, Duration, Option<&AtomicBool>) -> Result<Vec<u8>, String>,
> {
    BufferedCdcStream::new(timeout, cancel, write, read)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn otg_write_splits_into_16k_chunks_and_handles_partial_writes() {
        let payload: Vec<u8> = (0..(USB_BULK_CHUNK * 2 + 512))
            .map(|i| (i & 0xFF) as u8)
            .collect();
        let mut received = Vec::new();
        let mut call_lens = Vec::new();
        let mut step = 0usize;
        write_with(&payload, Duration::from_secs(5), None, |chunk, ms| {
            assert!(ms > 0 && ms <= 60_000);
            assert!(chunk.len() <= USB_BULK_CHUNK);
            call_lens.push(chunk.len());
            step += 1;
            let take = if step == 1 { 6000 } else { chunk.len() };
            received.extend_from_slice(&chunk[..take]);
            take as i32
        })
        .unwrap();
        assert_eq!(received, payload);
        assert!(call_lens.len() >= 3);
    }

    #[test]
    fn otg_write_stops_on_cancel() {
        let cancel = AtomicBool::new(false);
        let payload = vec![0x5Au8; USB_BULK_CHUNK * 2];
        let mut calls = 0usize;
        let err = write_with(&payload, Duration::from_secs(5), Some(&cancel), |chunk, _| {
            calls += 1;
            cancel.store(true, Ordering::SeqCst);
            chunk.len() as i32
        })
        .unwrap_err();
        assert!(err.starts_with("CANCELLED:"), "{err}");
        assert_eq!(calls, 1);
    }

    #[test]
    fn otg_write_rejects_zero_or_error_transfer() {
        let payload = vec![1u8; 64];
        assert!(write_with(&payload, Duration::from_secs(1), None, |_, _| -1).is_err());
        assert!(write_with(&payload, Duration::from_secs(1), None, |_, _| 0).is_err());
        assert!(write_with(&payload, Duration::from_secs(1), None, |_, _| 65).is_err());
    }

    #[test]
    fn otg_read_caps_single_transfer_at_16k() {
        let out = read_with(32 * 1024, Duration::from_secs(2), None, |buf, _| {
            assert_eq!(buf.len(), USB_BULK_CHUNK);
            buf[0] = 0xAA;
            buf[1] = 0x55;
            2
        })
        .unwrap();
        assert_eq!(out, vec![0xAA, 0x55]);
    }

    #[test]
    fn otg_read_rejects_oversized_request() {
        assert!(read_with(USB_MAX_READ_REQ + 1, Duration::from_secs(1), None, |_, _| 1).is_err());
    }

    #[test]
    fn cdc_stream_handles_coalesced_and_split_usb_packets() {
        let packets = vec![
            vec![0x81, 0x05, 0x00, b'h', b'e'],
            vec![],
            vec![b'l', b'l', b'o', 0x81, 0x00, 0x00],
        ];
        let mut idx = 0usize;
        let mut sent = Vec::new();
        let mut stream = BufferedCdcStream::new(
            Duration::from_secs(2),
            None,
            |data, _, _| {
                sent.extend_from_slice(data);
                Ok(())
            },
            |_, _, _| {
                let p = packets.get(idx).cloned().unwrap_or_default();
                idx += 1;
                Ok(p)
            },
        );
        stream.write_all(&[1, 0, 0]).unwrap();
        let mut hdr = [0u8; 3];
        stream.read_exact(&mut hdr).unwrap();
        assert_eq!(hdr, [0x81, 0x05, 0x00]);
        let mut body = [0u8; 5];
        stream.read_exact(&mut body).unwrap();
        assert_eq!(&body, b"hello");
        let mut hdr2 = [0u8; 3];
        stream.read_exact(&mut hdr2).unwrap();
        assert_eq!(hdr2, [0x81, 0x00, 0x00]);
        drop(stream);
        assert_eq!(sent, vec![1, 0, 0]);
    }
}
