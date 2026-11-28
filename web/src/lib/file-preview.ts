export type PreviewKind = 'image' | 'pdf' | 'word' | 'text'
export const PDF_ASSET_PATH = 'preview-pdf/v6.5.438/'

const formats: Record<string, { kind: PreviewKind; mime?: string }> = {
  jpg: { kind: 'image', mime: 'image/jpeg' },
  jpeg: { kind: 'image', mime: 'image/jpeg' },
  png: { kind: 'image', mime: 'image/png' },
  gif: { kind: 'image', mime: 'image/gif' },
  webp: { kind: 'image', mime: 'image/webp' },
  bmp: { kind: 'image', mime: 'image/bmp' },
  avif: { kind: 'image', mime: 'image/avif' },
  ico: { kind: 'image', mime: 'image/x-icon' },
  pdf: { kind: 'pdf' },
  docx: { kind: 'word' },
}
const textExtensions = new Set(['txt', 'md', 'markdown', 'log', 'csv', 'tsv', 'json', 'xml', 'yaml', 'yml', 'ini', 'conf', 'toml', 'html', 'htm', 'css', 'js', 'ts', 'py', 'sql', 'sh', 'svg'])
export const previewLabels: Record<PreviewKind, string> = { image: '图片预览', pdf: 'PDF 预览', word: 'Word 预览', text: '文本预览' }
export const previewLimit: Record<PreviewKind, number> = { text: 2 * 1024 ** 2, image: 32 * 1024 ** 2, word: 16 * 1024 ** 2, pdf: 64 * 1024 ** 2 }

export function previewFormat(name: string) {
  const dot = name.lastIndexOf('.')
  if (dot === -1) return undefined
  const ext = name.slice(dot + 1).toLowerCase()
  return Object.hasOwn(formats, ext) ? formats[ext] : textExtensions.has(ext) ? { kind: 'text' as const } : undefined
}

export function decodePreviewText(data: Uint8Array) {
  if (data[0] === 0xff && data[1] === 0xfe) return new TextDecoder('utf-16le').decode(data)
  if (data[0] === 0xfe && data[1] === 0xff) return new TextDecoder('utf-16be').decode(data)
  if (data.includes(0)) throw new Error('文件不是可识别的纯文本。')
  try { return new TextDecoder('utf-8', { fatal: true }).decode(data) }
  catch { return new TextDecoder('gb18030').decode(data) }
}
