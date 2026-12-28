//! 纯 Rust ext2 只读解析器（完整支持直接块 + 一/二/三级间接块）。
//! 对齐 `tools/flash/ext2_read.py`。

use crate::models::SuperblockInfo;
use std::collections::BTreeMap;
use std::fs::{File, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::Path;

pub const EXT2_MAGIC: u16 = 0xEF53;
pub const SUPERBLOCK_OFFSET: usize = 1024;
pub const SUPERBLOCK_HEAD_BYTES: usize = 4096;

fn u16_le(buf: &[u8], off: usize) -> u16 {
    u16::from_le_bytes([buf[off], buf[off + 1]])
}

fn u32_le(buf: &[u8], off: usize) -> u32 {
    u32::from_le_bytes([buf[off], buf[off + 1], buf[off + 2], buf[off + 3]])
}

/// 解析镜像头 4 KiB 的 ext2 超级块（不抛异常，无效时 `valid_ext2 = false`）。
pub fn parse_ext2_superblock(buf_4k: &[u8]) -> SuperblockInfo {
    let mut info = SuperblockInfo::default();
    let base = SUPERBLOCK_OFFSET;
    if buf_4k.len() < base + 0x3C {
        return info;
    }
    info.magic = u16_le(buf_4k, base + 0x38);
    info.state = u16_le(buf_4k, base + 0x3A);
    if buf_4k.len() < base + 0x88 {
        info.valid_ext2 = false;
        return info;
    }

    info.inodes_count = u32_le(buf_4k, base);
    info.blocks_count = u32_le(buf_4k, base + 0x04);
    info.free_blocks = u32_le(buf_4k, base + 0x0C);
    info.free_inodes = u32_le(buf_4k, base + 0x10);
    let log_block_size = u32_le(buf_4k, base + 0x18);
    info.block_size = if log_block_size <= 6 {
        1024u32 << log_block_size
    } else {
        0
    };

    let label_slice = &buf_4k[base + 0x78..base + 0x88];
    let nul_pos = label_slice
        .iter()
        .position(|&b| b == 0)
        .unwrap_or(label_slice.len());
    info.label = String::from_utf8_lossy(&label_slice[..nul_pos])
        .trim()
        .to_string();

    let total_bytes = (info.blocks_count as u64).saturating_mul(info.block_size as u64);
    info.valid_ext2 = info.magic == EXT2_MAGIC
        && info.inodes_count > 0
        && info.blocks_count > 0
        && info.block_size >= 1024
        && info.block_size <= 65536
        && total_bytes >= 2048;
    info
}

#[derive(Debug, Clone)]
pub struct InodeMeta {
    #[allow(dead_code)]
    pub mode: u16,
    pub size: u64,
    pub blocks: [u32; 15],
}

pub struct Ext2Reader {
    file: File,
    pub block_size: u64,
    #[allow(dead_code)]
    pub blocks_count: u64,
    pub inodes_count: u64,
    pub inodes_per_group: u64,
    pub inode_size: u64,
    pub gdt_block: u64,
    ptrs_per_block: usize,
}

impl Ext2Reader {
    pub fn open(path: &Path) -> io::Result<Self> {
        let mut file = File::open(path)?;
        file.seek(SeekFrom::Start(1024))?;
        let mut sb = [0u8; 1024];
        file.read_exact(&mut sb)?;

        let magic = u16_le(&sb, 0x38);
        if magic != EXT2_MAGIC {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                format!("不是有效的 ext2 超级块 (magic=0x{magic:04X})"),
            ));
        }

        let inodes_count = u32_le(&sb, 0) as u64;
        let blocks_count = u32_le(&sb, 4) as u64;
        let first_data_block = u32_le(&sb, 20) as u64;
        let log_block_size = u32_le(&sb, 24);
        if log_block_size > 6 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                format!("非法 log_block_size: {log_block_size}"),
            ));
        }
        let block_size = 1024u64 << log_block_size;
        let inodes_per_group = u32_le(&sb, 40) as u64;
        if inodes_per_group == 0 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "inodes_per_group 为 0",
            ));
        }
        let rev = u32_le(&sb, 76);
        let inode_size = if rev >= 1 {
            u16_le(&sb, 88).max(128) as u64
        } else {
            128
        };
        let gdt_block = first_data_block + 1;
        let ptrs_per_block = (block_size / 4) as usize;

        Ok(Self {
            file,
            block_size,
            blocks_count,
            inodes_count,
            inodes_per_group,
            inode_size,
            gdt_block,
            ptrs_per_block,
        })
    }

    fn read_block(&mut self, blkno: u32) -> io::Result<Vec<u8>> {
        if blkno == 0 {
            return Ok(vec![0u8; self.block_size as usize]);
        }
        let off = (blkno as u64)
            .checked_mul(self.block_size)
            .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidData, "block 偏移溢出"))?;
        self.file.seek(SeekFrom::Start(off))?;
        let mut buf = vec![0u8; self.block_size as usize];
        self.file.read_exact(&mut buf)?;
        Ok(buf)
    }

    fn read_ptrs(&mut self, blkno: u32) -> io::Result<Vec<u32>> {
        let data = self.read_block(blkno)?;
        let mut out = Vec::with_capacity(data.len() / 4);
        for chunk in data.chunks_exact(4) {
            out.push(u32::from_le_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]));
        }
        Ok(out)
    }

    fn gdt_inode_table(&mut self, group_index: u64) -> io::Result<u64> {
        let off = self.gdt_block * self.block_size + group_index * 32;
        self.file.seek(SeekFrom::Start(off))?;
        let mut d = [0u8; 32];
        self.file.read_exact(&mut d)?;
        Ok(u32_le(&d, 8) as u64)
    }

    pub fn inode(&mut self, ino: u32) -> io::Result<InodeMeta> {
        if ino == 0 || (ino as u64) > self.inodes_count {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                format!("inode 号越界: {ino}"),
            ));
        }
        let gi = ((ino - 1) as u64) / self.inodes_per_group;
        let li = ((ino - 1) as u64) % self.inodes_per_group;
        let itab = self.gdt_inode_table(gi)?;
        let off = itab * self.block_size + li * self.inode_size;
        self.file.seek(SeekFrom::Start(off))?;
        let mut d = vec![0u8; self.inode_size as usize];
        self.file.read_exact(&mut d)?;

        let mode = u16_le(&d, 0);
        let size = u32_le(&d, 4) as u64;
        let mut blocks = [0u32; 15];
        for (i, slot) in blocks.iter_mut().enumerate() {
            *slot = u32_le(&d, 40 + i * 4);
        }
        Ok(InodeMeta { mode, size, blocks })
    }

    fn collect_blocks(&mut self, i_block: &[u32; 15], need: usize) -> io::Result<Vec<u32>> {
        let mut out = Vec::with_capacity(need);
        let ppb = self.ptrs_per_block;

        // 12 direct blocks
        for &b in &i_block[..12] {
            if out.len() >= need {
                return Ok(out);
            }
            out.push(b);
        }

        // single indirect
        if out.len() < need {
            if i_block[12] != 0 {
                for b in self.read_ptrs(i_block[12])? {
                    if out.len() >= need {
                        return Ok(out);
                    }
                    out.push(b);
                }
            } else {
                let pad = ppb.min(need - out.len());
                out.resize(out.len() + pad, 0);
            }
        }

        // double indirect
        if out.len() < need {
            if i_block[13] != 0 {
                for l1 in self.read_ptrs(i_block[13])? {
                    if out.len() >= need {
                        return Ok(out);
                    }
                    if l1 == 0 {
                        let pad = ppb.min(need - out.len());
                        out.resize(out.len() + pad, 0);
                        continue;
                    }
                    for b in self.read_ptrs(l1)? {
                        if out.len() >= need {
                            return Ok(out);
                        }
                        out.push(b);
                    }
                }
            } else {
                let pad = (ppb.saturating_mul(ppb)).min(need - out.len());
                out.resize(out.len() + pad, 0);
            }
        }

        // triple indirect
        if out.len() < need && i_block[14] != 0 {
            for l1 in self.read_ptrs(i_block[14])? {
                if out.len() >= need {
                    return Ok(out);
                }
                if l1 == 0 {
                    let pad = (ppb.saturating_mul(ppb)).min(need - out.len());
                    out.resize(out.len() + pad, 0);
                    continue;
                }
                for l2 in self.read_ptrs(l1)? {
                    if out.len() >= need {
                        return Ok(out);
                    }
                    if l2 == 0 {
                        let pad = ppb.min(need - out.len());
                        out.resize(out.len() + pad, 0);
                        continue;
                    }
                    for b in self.read_ptrs(l2)? {
                        if out.len() >= need {
                            return Ok(out);
                        }
                        out.push(b);
                    }
                }
            }
        }

        out.truncate(need);
        Ok(out)
    }

    pub fn read_file(&mut self, ino: u32, max_size: u64) -> io::Result<(InodeMeta, Vec<u8>)> {
        let meta = self.inode(ino)?;
        if meta.size > max_size {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                format!("inode {ino} 文件大小 {} 超出上限 {max_size}", meta.size),
            ));
        }
        let need = ((meta.size + self.block_size - 1) / self.block_size) as usize;
        let blocks = self.collect_blocks(&meta.blocks, need)?;
        let mut out = Vec::with_capacity(meta.size as usize);
        let mut remaining = meta.size as usize;
        for b in blocks {
            if remaining == 0 {
                break;
            }
            let data = self.read_block(b)?;
            let take = remaining.min(data.len());
            out.extend_from_slice(&data[..take]);
            remaining -= take;
        }
        Ok((meta, out))
    }

    pub fn read_dir(&mut self, ino: u32) -> io::Result<Vec<(String, u32, u8)>> {
        let (_, data) = self.read_file(ino, 16 * 1024 * 1024)?;
        let mut entries = Vec::new();
        let mut pos = 0usize;
        while pos + 8 <= data.len() {
            let entry_ino = u32_le(&data, pos);
            let rec_len = u16_le(&data, pos + 4) as usize;
            let name_len = data[pos + 6] as usize;
            let file_type = data[pos + 7];
            if rec_len == 0 || pos + rec_len > data.len() {
                break;
            }
            if entry_ino != 0 && pos + 8 + name_len <= data.len() {
                let name = String::from_utf8_lossy(&data[pos + 8..pos + 8 + name_len]).to_string();
                if name != "." && name != ".." {
                    entries.push((name, entry_ino, file_type));
                }
            }
            pos += rec_len;
        }
        Ok(entries)
    }

    pub fn lookup(&mut self, path: &str) -> io::Result<Option<u32>> {
        let mut cur = 2u32;
        for part in path.split('/').filter(|p| !p.is_empty()) {
            let mut found = None;
            for (name, ino, _) in self.read_dir(cur)? {
                if name == part {
                    found = Some(ino);
                    break;
                }
            }
            match found {
                Some(next) => cur = next,
                None => return Ok(None),
            }
        }
        Ok(Some(cur))
    }
}

fn put_u16_le(buf: &mut [u8], off: usize, val: u16) {
    buf[off..off + 2].copy_from_slice(&val.to_le_bytes());
}

fn put_u32_le(buf: &mut [u8], off: usize, val: u32) {
    buf[off..off + 4].copy_from_slice(&val.to_le_bytes());
}

/// 纯 Rust 原地替换 ext2 镜像内已存在的常规文件（免 WSL / 免 debugfs）：
/// 严格维护 block bitmap、group descriptor `bg_free_blocks_count`、superblock `s_free_blocks_count`、
/// inode `i_size` / `i_blocks`(512B 扇区数) / `i_mode` / `uid=0` / `gid=0` 及直接/一/二级间接块，
/// 满足 `e2fsck -fn` 零错误要求，并在写后立刻回读校验字节完全一致。
pub fn replace_regular_file_in_ext2(
    img_path: &Path,
    target_path: &str,
    new_data: &[u8],
    mode: u16,
) -> Result<(), String> {
    // 1. 先定位目标文件 inode
    let target_ino = {
        let mut reader = Ext2Reader::open(img_path)
            .map_err(|e| format!("打开 ext2 镜像失败: {e}"))?;
        reader
            .lookup(target_path)
            .map_err(|e| format!("查找 ext2 路径 {target_path} 失败: {e}"))?
            .ok_or_else(|| format!("ext2 镜像中未找到目标文件 {target_path}，无法原地替换"))?
    };

    let mut file = OpenOptions::new()
        .read(true)
        .write(true)
        .open(img_path)
        .map_err(|e| format!("以读写模式打开镜像失败: {e}"))?;

    // 2. 读取主超级块并校验 classic ext2 特性兼容
    let mut sb = [0u8; 1024];
    file.seek(SeekFrom::Start(1024))
        .and_then(|_| file.read_exact(&mut sb))
        .map_err(|e| format!("读取 ext2 超级块失败: {e}"))?;

    let magic = u16_le(&sb, 0x38);
    if magic != EXT2_MAGIC {
        return Err(format!("无效 ext2 超级块 (magic=0x{magic:04X})"));
    }
    let blocks_count = u32_le(&sb, 0x04) as u64;
    let mut free_blocks_count = u32_le(&sb, 0x0C);
    let first_data_block = u32_le(&sb, 0x14) as u64;
    let log_block_size = u32_le(&sb, 0x18);
    if log_block_size > 4 {
        return Err(format!("不支持的 ext2 log_block_size={log_block_size}"));
    }
    let block_size = 1024u64 << log_block_size;
    let blocks_per_group = u32_le(&sb, 0x20) as u64;
    let inodes_per_group = u32_le(&sb, 0x28) as u64;
    let rev = u32_le(&sb, 0x4C);
    let inode_size = if rev >= 1 {
        u16_le(&sb, 0x58).max(128) as u64
    } else {
        128
    };
    let feature_incompat = u32_le(&sb, 0x60);
    let feature_ro_compat = u32_le(&sb, 0x64);
    // 拒绝 ext4 extents / 64bit / metadata_csum 等非 classic ext2 布局
    if (feature_incompat & (0x0040 | 0x0080)) != 0 || (feature_ro_compat & 0x0400) != 0 {
        return Err(format!(
            "镜像启用了非 classic ext2 特性 (incompat=0x{feature_incompat:X}, ro_compat=0x{feature_ro_compat:X})，请改用 WSL/SSH 后端"
        ));
    }
    if blocks_per_group == 0 || inodes_per_group == 0 {
        return Err("ext2 超级块 group 参数非法".into());
    }
    let num_groups = (blocks_count - first_data_block).div_ceil(blocks_per_group);
    let gdt_offset = (first_data_block + 1) * block_size;
    let ptrs_per_block = (block_size / 4) as usize;
    let max_supported_blocks = 12 + ptrs_per_block + ptrs_per_block * ptrs_per_block;
    let need_data_blocks = new_data.len().div_ceil(block_size as usize);
    if need_data_blocks > max_supported_blocks {
        return Err(format!(
            "待注入文件过大 ({} B)，超出二级间接块上限",
            new_data.len()
        ));
    }

    // 3. 读取全部 Group Descriptor 表
    let mut gdt = vec![0u8; (num_groups as usize) * 32];
    file.seek(SeekFrom::Start(gdt_offset))
        .and_then(|_| file.read_exact(&mut gdt))
        .map_err(|e| format!("读取 GDT 失败: {e}"))?;

    // 4. 读取目标 inode
    let target_group = ((target_ino - 1) as u64) / inodes_per_group;
    let target_local_idx = ((target_ino - 1) as u64) % inodes_per_group;
    let itab_blk = u32_le(&gdt, (target_group as usize) * 32 + 8) as u64;
    let inode_offset = itab_blk * block_size + target_local_idx * inode_size;
    let mut inode_buf = vec![0u8; inode_size as usize];
    file.seek(SeekFrom::Start(inode_offset))
        .and_then(|_| file.read_exact(&mut inode_buf))
        .map_err(|e| format!("读取 inode {target_ino} 失败: {e}"))?;

    let old_mode = u16_le(&inode_buf, 0);
    let old_nlink = u16_le(&inode_buf, 26);
    let old_flags = u32_le(&inode_buf, 32);
    if (old_mode & 0xF000) != 0x8000 {
        return Err(format!("{target_path} 不是常规文件 (mode=0o{old_mode:o})"));
    }
    if old_nlink != 1 {
        return Err(format!(
            "{target_path} 硬链接数={old_nlink} != 1，为安全起见拒绝原地替换"
        ));
    }
    if (old_flags & 0x0008_0000) != 0 {
        return Err(format!("{target_path} 使用了 ext4 extents，请改用 WSL/SSH 后端"));
    }

    let read_blk_u32s = |f: &mut File, blkno: u32| -> Result<Vec<u32>, String> {
        let mut buf = vec![0u8; block_size as usize];
        f.seek(SeekFrom::Start((blkno as u64) * block_size))
            .and_then(|_| f.read_exact(&mut buf))
            .map_err(|e| format!("读取间接块 {blkno} 失败: {e}"))?;
        Ok(buf
            .chunks_exact(4)
            .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
            .collect())
    };

    // 5. 收集旧 inode 占用的全部块（数据块 + 所有间接元数据块）
    let mut old_blocks_to_free: Vec<u32> = Vec::new();
    let mut old_iblock = [0u32; 15];
    for (i, slot) in old_iblock.iter_mut().enumerate() {
        *slot = u32_le(&inode_buf, 40 + i * 4);
    }
    for &b in &old_iblock[..12] {
        if b != 0 {
            old_blocks_to_free.push(b);
        }
    }
    if old_iblock[12] != 0 {
        for b in read_blk_u32s(&mut file, old_iblock[12])? {
            if b != 0 {
                old_blocks_to_free.push(b);
            }
        }
        old_blocks_to_free.push(old_iblock[12]);
    }
    if old_iblock[13] != 0 {
        for l1 in read_blk_u32s(&mut file, old_iblock[13])? {
            if l1 != 0 {
                for b in read_blk_u32s(&mut file, l1)? {
                    if b != 0 {
                        old_blocks_to_free.push(b);
                    }
                }
                old_blocks_to_free.push(l1);
            }
        }
        old_blocks_to_free.push(old_iblock[13]);
    }
    if old_iblock[14] != 0 {
        for l1 in read_blk_u32s(&mut file, old_iblock[14])? {
            if l1 != 0 {
                for l2 in read_blk_u32s(&mut file, l1)? {
                    if l2 != 0 {
                        for b in read_blk_u32s(&mut file, l2)? {
                            if b != 0 {
                                old_blocks_to_free.push(b);
                            }
                        }
                        old_blocks_to_free.push(l2);
                    }
                }
                old_blocks_to_free.push(l1);
            }
        }
        old_blocks_to_free.push(old_iblock[14]);
    }

    // 块位图按需加载缓存（group -> bitmap bytes）
    let mut bitmaps: BTreeMap<u64, Vec<u8>> = BTreeMap::new();
    let load_bitmap = |f: &mut File,
                       gdt_ref: &[u8],
                       cache: &mut BTreeMap<u64, Vec<u8>>,
                       g: u64|
     -> Result<(), String> {
        if !cache.contains_key(&g) {
            let bmap_blk = u32_le(gdt_ref, (g as usize) * 32) as u64;
            let mut bm = vec![0u8; block_size as usize];
            f.seek(SeekFrom::Start(bmap_blk * block_size))
                .and_then(|_| f.read_exact(&mut bm))
                .map_err(|e| format!("读取 group {g} 块位图失败: {e}"))?;
            cache.insert(g, bm);
        }
        Ok(())
    };

    // 6. 释放所有旧块
    for blk in old_blocks_to_free {
        let b64 = blk as u64;
        if b64 < first_data_block || b64 >= blocks_count {
            return Err(format!("旧 inode 含越界块号 {blk}"));
        }
        let g = (b64 - first_data_block) / blocks_per_group;
        let bit = ((b64 - first_data_block) % blocks_per_group) as usize;
        load_bitmap(&mut file, &gdt, &mut bitmaps, g)?;
        let bm = bitmaps.get_mut(&g).unwrap();
        let byte_idx = bit / 8;
        let mask = 1u8 << (bit % 8);
        if (bm[byte_idx] & mask) != 0 {
            bm[byte_idx] &= !mask;
            let cur_g_free = u16_le(&gdt, (g as usize) * 32 + 12);
            put_u16_le(&mut gdt, (g as usize) * 32 + 12, cur_g_free.saturating_add(1));
            free_blocks_count = free_blocks_count.saturating_add(1);
        }
    }

    // 7. 计算所需总块数（数据块 + 间接块）并提前检查空闲空间
    let indirect_meta_blocks = if need_data_blocks <= 12 {
        0
    } else if need_data_blocks <= 12 + ptrs_per_block {
        1
    } else {
        let rem = need_data_blocks - 12 - ptrs_per_block;
        let l1_count = rem.div_ceil(ptrs_per_block);
        1 + 1 + l1_count
    };
    let total_alloc_blocks = need_data_blocks + indirect_meta_blocks;
    if (total_alloc_blocks as u32) > free_blocks_count {
        return Err(format!(
            "ext2 镜像剩余块不足：需要 {total_alloc_blocks} 块，仅剩 {free_blocks_count} 块"
        ));
    }

    // 分配器：从目标文件所属块组开始轮询分配空闲块
    let alloc_block = |f: &mut File,
                       gdt_mut: &mut [u8],
                       free_total: &mut u32,
                       cache: &mut BTreeMap<u64, Vec<u8>>|
     -> Result<u32, String> {
        for offset in 0..num_groups {
            let g = (target_group + offset) % num_groups;
            let g_free = u16_le(gdt_mut, (g as usize) * 32 + 12);
            if g_free == 0 {
                continue;
            }
            load_bitmap(f, gdt_mut, cache, g)?;
            let bm = cache.get_mut(&g).unwrap();
            let g_start = first_data_block + g * blocks_per_group;
            let g_len = blocks_per_group.min(blocks_count - g_start) as usize;
            for bit in 0..g_len {
                let byte_idx = bit / 8;
                let mask = 1u8 << (bit % 8);
                if (bm[byte_idx] & mask) == 0 {
                    bm[byte_idx] |= mask;
                    put_u16_le(gdt_mut, (g as usize) * 32 + 12, g_free - 1);
                    *free_total -= 1;
                    return Ok((g_start + bit as u64) as u32);
                }
            }
        }
        Err("ext2 块位图未找到可用空闲块".into())
    };

    let write_full_block = |f: &mut File, blkno: u32, payload: &[u8]| -> Result<(), String> {
        let mut buf = vec![0u8; block_size as usize];
        let take = payload.len().min(buf.len());
        buf[..take].copy_from_slice(&payload[..take]);
        f.seek(SeekFrom::Start((blkno as u64) * block_size))
            .and_then(|_| f.write_all(&buf))
            .map_err(|e| format!("写入数据块 {blkno} 失败: {e}"))
    };

    let write_ptr_block = |f: &mut File, blkno: u32, ptrs: &[u32]| -> Result<(), String> {
        let mut buf = vec![0u8; block_size as usize];
        for (i, &p) in ptrs.iter().enumerate() {
            put_u32_le(&mut buf, i * 4, p);
        }
        f.seek(SeekFrom::Start((blkno as u64) * block_size))
            .and_then(|_| f.write_all(&buf))
            .map_err(|e| format!("写入间接块 {blkno} 失败: {e}"))
    };

    // 8. 分配并写入全部数据块
    let mut data_blks = Vec::with_capacity(need_data_blocks);
    for idx in 0..need_data_blocks {
        let blk = alloc_block(&mut file, &mut gdt, &mut free_blocks_count, &mut bitmaps)?;
        let start = idx * (block_size as usize);
        let end = (start + block_size as usize).min(new_data.len());
        write_full_block(&mut file, blk, &new_data[start..end])?;
        data_blks.push(blk);
    }

    // 9. 组装直接块 + 一级/二级间接块
    let mut new_iblock = [0u32; 15];
    let direct_n = need_data_blocks.min(12);
    new_iblock[..direct_n].copy_from_slice(&data_blks[..direct_n]);

    if need_data_blocks > 12 {
        let s_end = (12 + ptrs_per_block).min(need_data_blocks);
        let s_blk = alloc_block(&mut file, &mut gdt, &mut free_blocks_count, &mut bitmaps)?;
        write_ptr_block(&mut file, s_blk, &data_blks[12..s_end])?;
        new_iblock[12] = s_blk;
    }

    if need_data_blocks > 12 + ptrs_per_block {
        let d_blk = alloc_block(&mut file, &mut gdt, &mut free_blocks_count, &mut bitmaps)?;
        let mut l1_ptrs = Vec::new();
        for chunk in data_blks[12 + ptrs_per_block..].chunks(ptrs_per_block) {
            let l1_blk = alloc_block(&mut file, &mut gdt, &mut free_blocks_count, &mut bitmaps)?;
            write_ptr_block(&mut file, l1_blk, chunk)?;
            l1_ptrs.push(l1_blk);
        }
        write_ptr_block(&mut file, d_blk, &l1_ptrs)?;
        new_iblock[13] = d_blk;
    }

    // 10. 更新 inode 元数据（mode / uid=0 / gid=0 / size / i_blocks / i_block）
    put_u16_le(&mut inode_buf, 0, 0x8000 | (mode & 0x0FFF));
    put_u16_le(&mut inode_buf, 2, 0); // uid = 0
    put_u32_le(&mut inode_buf, 4, new_data.len() as u32);
    put_u16_le(&mut inode_buf, 24, 0); // gid = 0
    let sectors_512 = (total_alloc_blocks as u64) * (block_size / 512);
    put_u32_le(&mut inode_buf, 28, sectors_512 as u32);
    for (i, &b) in new_iblock.iter().enumerate() {
        put_u32_le(&mut inode_buf, 40 + i * 4, b);
    }
    if inode_buf.len() >= 112 {
        put_u32_le(&mut inode_buf, 108, 0); // i_size_high = 0
    }
    if inode_buf.len() >= 124 {
        put_u16_le(&mut inode_buf, 120, 0); // i_uid_high = 0
        put_u16_le(&mut inode_buf, 122, 0); // i_gid_high = 0
    }
    file.seek(SeekFrom::Start(inode_offset))
        .and_then(|_| file.write_all(&inode_buf))
        .map_err(|e| format!("写回 inode {target_ino} 失败: {e}"))?;

    // 11. 写回所有修改过的块位图、GDT 与主超级块
    for (g, bm) in &bitmaps {
        let bmap_blk = u32_le(&gdt, (*g as usize) * 32) as u64;
        file.seek(SeekFrom::Start(bmap_blk * block_size))
            .and_then(|_| file.write_all(bm))
            .map_err(|e| format!("写回 group {g} 块位图失败: {e}"))?;
    }
    file.seek(SeekFrom::Start(gdt_offset))
        .and_then(|_| file.write_all(&gdt))
        .map_err(|e| format!("写回 GDT 失败: {e}"))?;
    put_u32_le(&mut sb, 0x0C, free_blocks_count);
    file.seek(SeekFrom::Start(1024))
        .and_then(|_| file.write_all(&sb))
        .map_err(|e| format!("写回超级块失败: {e}"))?;
    file.sync_all().map_err(|e| format!("刷新镜像落盘失败: {e}"))?;
    drop(file);

    // 12. 立刻回读校验新写入的文件内容完全一致
    let mut verifier = Ext2Reader::open(img_path)
        .map_err(|e| format!("回读打开镜像失败: {e}"))?;
    let (_, readback) = verifier
        .read_file(target_ino, (new_data.len() as u64) + 4096)
        .map_err(|e| format!("回读校验 {target_path} 失败: {e}"))?;
    if readback != new_data {
        return Err(format!(
            "纯 Rust ext2 写后回读不一致 ({target_path}: expected {} B, got {} B)",
            new_data.len(),
            readback.len()
        ));
    }
    Ok(())
}
