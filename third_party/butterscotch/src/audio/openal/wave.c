// From https://gist.github.com/SteelPh0enix/e44d4a030dd8816309af84809ed75604

#include "wave.h"
#include <stdio.h>
#include <string.h>
#include "binary_utils.h"
#include "utils.h"

// Convert 32-bit unsigned little-endian value to big-endian from byte array
static inline uint32_t little2big_u32(uint8_t const* data) {
  return data[0] | (data[1] << 8) | (data[2] << 16) | (data[3] << 24);
}

// Convert 16-bit unsigned little-endian value to big-endian from byte array
static inline uint16_t little2big_u16(uint8_t const* data) {
  return data[0] | (data[1] << 8);
}

// Copy n bytes from source to destination and terminate the destination with
// null character. Destination must be at least (amount + 1) bytes big to
// account for null character.
static inline void bytes_to_string(uint8_t const* source,
                                   char* destination,
                                   size_t amount) {
  memcpy(destination, source, amount);
  destination[amount] = '\0';
}

// Parse the header of WAV file and return WAVFile structure with header and
// pointer to data
WAVFile WAV_ParseFileData(uint8_t const* data) {
  WAVFile file;
  uint8_t const* data_ptr = data;

  bytes_to_string(data_ptr, file.header.file_id, 4);
  data_ptr += 4;

  file.header.file_size = little2big_u32(data_ptr);
  data_ptr += 4;

  bytes_to_string(data_ptr, file.header.format, 4);
  data_ptr += 4;

  bytes_to_string(data_ptr, file.header.subchunk_id, 4);
  data_ptr += 4;

  file.header.subchunk_size = little2big_u32(data_ptr);
  data_ptr += 4;

  file.header.audio_format = little2big_u16(data_ptr);
  data_ptr += 2;

  file.header.number_of_channels = little2big_u16(data_ptr);
  data_ptr += 2;

  file.header.sample_rate = little2big_u32(data_ptr);
  data_ptr += 4;

  file.header.byte_rate = little2big_u32(data_ptr);
  data_ptr += 4;

  file.header.block_align = little2big_u16(data_ptr);
  data_ptr += 2;

  file.header.bits_per_sample = little2big_u16(data_ptr);
  data_ptr += 2;

  bytes_to_string(data_ptr, file.header.data_id, 4);
  data_ptr += 4;

  file.header.data_size = little2big_u32(data_ptr);
  data_ptr += 4;

  // memcpy so we don't byteswap the original data more than once
  file.data = (uint8_t *)malloc(file.header.data_size);
  if (file.data == NULL) {
    file.data_length = 0;
    return file;
  }
  memcpy(file.data, data_ptr, file.header.data_size);
  file.data_length = file.header.data_size;

  if (file.header.bits_per_sample == 16) {
    for (size_t i = 0; i < (file.header.data_size / 2); i++) {
        uint8_t* p = (uint8_t*)file.data + i * 2;

        uint16_t val = (uint16_t)(p[0] | (p[1] << 8));
        val = BinaryUtils_toLittle16(val);

        p[0] = (uint8_t)(val & 0xFF);
        p[1] = (uint8_t)(val >> 8);
      }
  }

  return file;
}

static WAVFile WAV_ParseFileDataSizedInternal(uint8_t* data, size_t size,
                                               int copyPcm) {
  WAVFile file;
  memset(&file, 0, sizeof(file));
  if (data == NULL || size < 12 || memcmp(data, "RIFF", 4) != 0 ||
      memcmp(data + 8, "WAVE", 4) != 0) return file;

  memcpy(file.header.file_id, "RIFF", 5);
  memcpy(file.header.format, "WAVE", 5);
  file.header.file_size = (uint32_t)(size > 8 ? size - 8 : 0);

  const uint8_t* pcm = NULL;
  uint32_t pcmSize = 0;
  size_t offset = 12;
  while (offset + 8 <= size) {
    const uint8_t* chunk = data + offset;
    uint32_t chunkSize = little2big_u32(chunk + 4);
    size_t payload = offset + 8;
    if (payload > size || chunkSize > size - payload) return file;

    if (memcmp(chunk, "fmt ", 4) == 0 && chunkSize >= 16) {
      memcpy(file.header.subchunk_id, "fmt ", 5);
      file.header.subchunk_size = chunkSize;
      file.header.audio_format = little2big_u16(data + payload);
      file.header.number_of_channels = little2big_u16(data + payload + 2);
      file.header.sample_rate = little2big_u32(data + payload + 4);
      file.header.byte_rate = little2big_u32(data + payload + 8);
      file.header.block_align = little2big_u16(data + payload + 12);
      file.header.bits_per_sample = little2big_u16(data + payload + 14);
    } else if (memcmp(chunk, "data", 4) == 0) {
      pcm = data + payload;
      pcmSize = chunkSize;
      memcpy(file.header.data_id, "data", 5);
    }

    offset = payload + chunkSize + (chunkSize & 1U);
  }

  if (pcm == NULL || pcmSize == 0 || file.header.number_of_channels == 0 ||
      file.header.sample_rate == 0 ||
      (file.header.bits_per_sample != 8 && file.header.bits_per_sample != 16) ||
      (file.header.audio_format != 1 && file.header.audio_format != 3)) return file;

  if (copyPcm) {
    file.data = (uint8_t*)malloc(pcmSize);
    if (file.data == NULL) return file;
    memcpy(file.data, pcm, pcmSize);
  } else {
    file.data = (uint8_t*)pcm;
  }
  file.data_length = pcmSize;
  file.header.data_size = pcmSize;
  return file;
}

WAVFile WAV_ParseFileDataSized(uint8_t const* data, size_t size) {
  return WAV_ParseFileDataSizedInternal((uint8_t*)data, size, 1);
}

WAVFile WAV_ParseFileDataViewSized(uint8_t* data, size_t size) {
  return WAV_ParseFileDataSizedInternal(data, size, 0);
}
