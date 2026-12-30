use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

extern "C" {
    fn android_usb(read: i32, data: *mut u8, len: i32, timeout: i32) -> i32;
}

fn transfer(read: bool, buf: &mut [u8], timeout: Duration, cancel: Option<&AtomicBool>) -> Result<usize, String> {
    if cancel.is_some_and(|flag| flag.load(Ordering::SeqCst)) {
        return Err("CANCELLED: USB 操作中止，未自动回滚".into());
    }
    let len = i32::try_from(buf.len()).map_err(|_| "USB 数据过长")?;
    // JNI keeps the connection alive on this same worker thread until the synchronous call returns.
    let n = unsafe { android_usb(read as i32, buf.as_mut_ptr(), len, timeout.as_millis().clamp(1, 60000) as i32) };
    if n <= 0 || n > len || (!read && n != len) {
        return Err(format!("USB 传输未完成 ({n}/{len})。请检查 OTG 连接、权限和相机供电"));
    }
    Ok(n as usize)
}

pub fn write(data: &[u8], timeout: Duration, cancel: Option<&AtomicBool>) -> Result<(), String> {
    transfer(false, &mut data.to_vec(), timeout, cancel).map(|_| ())
}

pub fn read(len: usize, timeout: Duration, cancel: Option<&AtomicBool>) -> Result<Vec<u8>, String> {
    if len > 8 * 1024 * 1024 { return Err("USB 请求过大".into()); }
    let mut data = vec![0; len];
    let n = transfer(true, &mut data, timeout, cancel)?;
    data.truncate(n);
    Ok(data)
}
