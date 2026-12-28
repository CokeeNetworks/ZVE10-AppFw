//! 纯 Rust ext2 只读解析器（完整支持直接块 + 一/二/三级间接块）。
//! 对齐 `tools/flash/ext2_read.py`。

use crate::models::SuperblockInfo;
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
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
