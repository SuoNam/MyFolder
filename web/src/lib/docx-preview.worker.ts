import mammoth from 'mammoth'

// The renderer accepts standard single-disk OOXML archives only. Check the
// declared expansion size before handing the archive to the parser.
function checkArchive(buffer: ArrayBuffer) {
  const data = new DataView(buffer)
  let end = data.byteLength - 22
  const floor = Math.max(0, end - 65535)
  for (; end >= floor; end--) {
    if (data.getUint32(end, true) === 0x06054b50 && end + 22 + data.getUint16(end + 20, true) === data.byteLength) break
  }
  if (end < floor) throw new Error('无法识别此 Word 文件。')
  const count = data.getUint16(end + 10, true)
  const size = data.getUint32(end + 12, true)
  let offset = data.getUint32(end + 16, true)
  if (data.getUint16(end + 4, true) || data.getUint16(end + 6, true) || count > 4096 || offset + size !== end)
    throw new Error('此 Word 文件结构暂不支持预览。')
  let expanded = 0
  for (let i = 0; i < count; i++) {
    if (offset + 46 > end || data.getUint32(offset, true) !== 0x02014b50) throw new Error('Word 文件目录不完整。')
    expanded += data.getUint32(offset + 24, true)
    if (expanded > 64 * 1024 ** 2) throw new Error('Word 文档展开后太大，请下载后打开。')
    offset += 46 + data.getUint16(offset + 28, true) + data.getUint16(offset + 30, true) + data.getUint16(offset + 32, true)
  }
  if (offset !== end) throw new Error('Word 文件目录不完整。')
}

self.onmessage = async (event: MessageEvent<ArrayBuffer>) => {
  try {
    checkArchive(event.data)
    const allowedImages = new Set(['image/png', 'image/jpeg', 'image/gif', 'image/webp', 'image/bmp'])
    const { value } = await mammoth.convertToHtml({ arrayBuffer: event.data }, {
      externalFileAccess: false, includeEmbeddedStyleMap: false,
      convertImage: mammoth.images.imgElement(async image => {
        if (!allowedImages.has(image.contentType)) return { src: '' }
        const contents = await image.readAsBase64String()
        return { src: contents.length <= 8 * 1024 ** 2 ? `data:${image.contentType};base64,${contents}` : '' }
      }),
    })
    if (value.length > 24 * 1024 ** 2) throw new Error('Word 预览内容太多，请下载后打开。')
    self.postMessage({ html: value })
  } catch (err) {
    self.postMessage({ error: err instanceof Error ? err.message : '无法预览 Word 文件。' })
  }
}
