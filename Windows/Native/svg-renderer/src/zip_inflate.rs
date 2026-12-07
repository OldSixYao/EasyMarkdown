use crate::rust_result;
use miniz_oxide::inflate::TINFLStatus;
use miniz_oxide::inflate::core::{
    DecompressorOxide, TINFL_LZ_DICT_SIZE, decompress, inflate_flags,
};
use std::ffi::c_void;

const MAX_MEMBER_BYTES: usize = 64 * 1024 * 1024;
type ReadBlock = unsafe extern "C" fn(*mut c_void, usize, *mut u8, usize) -> bool;
type WriteBlock = unsafe extern "C" fn(*mut c_void, *const u8, usize) -> bool;

fn expand(
    encoded: usize,
    decoded: usize,
    mut read: impl FnMut(usize, &mut [u8]) -> bool,
    mut write: impl FnMut(&[u8]) -> bool,
) -> bool {
    let mut state = Box::<DecompressorOxide>::default();
    let mut input = [0; 32 * 1024];
    let mut window = [0; TINFL_LZ_DICT_SIZE];
    let (mut read_bytes, mut written) = (0, 0);
    let (mut begin, mut end, mut cursor) = (0, 0, 0);
    loop {
        if begin == end && read_bytes < encoded {
            end = input.len().min(encoded - read_bytes);
            begin = 0;
            if !read(read_bytes, &mut input[..end]) {
                return false;
            }
            read_bytes += end;
        }
        let flags = if read_bytes < encoded {
            inflate_flags::TINFL_FLAG_HAS_MORE_INPUT
        } else {
            0
        };
        let (status, consumed, produced) =
            decompress(&mut state, &input[begin..end], &mut window, cursor, flags);
        begin += consumed;
        if !matches!(
            status,
            TINFLStatus::Done | TINFLStatus::HasMoreOutput | TINFLStatus::NeedsMoreInput
        ) || produced > decoded - written
            || (produced != 0 && !write(&window[cursor..cursor + produced]))
        {
            return false;
        }
        written += produced;
        cursor = (cursor + produced) % window.len();
        if status == TINFLStatus::Done {
            // Refuse trailing bytes or a stream which does not match the ZIP directory.
            return written == decoded && begin == end && read_bytes == encoded;
        }
        if consumed == 0 && produced == 0 {
            return false;
        }
    }
}

/// The callbacks fill or read exactly the supplied block. They must not retain a pointer or unwind.
#[unsafe(no_mangle)]
unsafe extern "C" fn easymarkdown_inflate_zip_member(
    encoded: usize,
    decoded: usize,
    read: Option<ReadBlock>,
    write: Option<WriteBlock>,
    context: *mut c_void,
) -> bool {
    let (Some(read), Some(write)) = (read, write) else {
        return false;
    };
    if !(1..=MAX_MEMBER_BYTES).contains(&encoded) || !(1..=MAX_MEMBER_BYTES).contains(&decoded) {
        return false;
    }
    rust_result(|| {
        expand(
            encoded,
            decoded,
            |offset, output| unsafe { read(context, offset, output.as_mut_ptr(), output.len()) },
            |output| unsafe { write(context, output.as_ptr(), output.len()) },
        )
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use miniz_oxide::deflate::compress_to_vec;

    #[test]
    fn inflates_repeated_data_across_multiple_dictionary_turns() {
        let source = b"Compressed release notice.\n".repeat(10_000);
        let compressed = compress_to_vec(&source, 9);
        let mut result = Vec::new();
        assert!(expand(
            compressed.len(),
            source.len(),
            |index, buffer| {
                buffer.copy_from_slice(&compressed[index..index + buffer.len()]);
                true
            },
            |block| {
                result.extend_from_slice(block);
                true
            }
        ));
        assert_eq!(result, source);
    }
}
