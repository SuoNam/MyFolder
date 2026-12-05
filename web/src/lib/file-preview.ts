export type PreviewKind = 'image' | 'pdf' | 'word' | 'office' | 'text'
export const PDF_ASSET_PATH = 'preview-pdf/v6.5.438/'
export const CONVERTED_PDF_LIMIT = 32 * 1024 ** 2

type PreviewFormat = { kind: PreviewKind; mime?: string; verifyText?: boolean }
const formats: Record<string, PreviewFormat> = {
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
  doc: { kind: 'office' },
  ppt: { kind: 'office' },
  pptx: { kind: 'office' },
}
const textExtensions = new Set(['txt', 'md', 'markdown', 'log', 'csv', 'tsv', 'json', 'xml', 'yaml', 'yml', 'ini', 'conf', 'toml', 'html', 'htm', 'css', 'js', 'ts', 'py', 'sql', 'sh', 'svg', 'c', 'cpp', 'h'])
export const previewLabels: Record<PreviewKind, string> = { image: '图片预览', pdf: 'PDF 预览', word: 'Word 预览', office: 'Office 文档预览', text: '文本预览' }
export const previewLimit: Record<PreviewKind, number> = { text: 2 * 1024 ** 2, image: 32 * 1024 ** 2, word: 16 * 1024 ** 2, office: 16 * 1024 ** 2, pdf: 64 * 1024 ** 2 }

export function previewFormat(name: string): PreviewFormat | undefined {
  const dot = name.lastIndexOf('.')
  if (dot <= 0 || dot === name.length - 1) return { kind: 'text', verifyText: true }
  const ext = name.slice(dot + 1).toLowerCase()
  return Object.hasOwn(formats, ext) ? formats[ext] : textExtensions.has(ext) ? { kind: 'text' } : undefined
}

export function decodePreviewText(data: Uint8Array, verifyText = false) {
  const invalid = () => new Error('文件不是可识别的纯文本。')
  let text: string
  try {
    if (data[0] === 0xff && data[1] === 0xfe) text = new TextDecoder('utf-16le', { fatal: verifyText }).decode(data)
    else if (data[0] === 0xfe && data[1] === 0xff) text = new TextDecoder('utf-16be', { fatal: verifyText }).decode(data)
    else {
      if (data.includes(0)) throw invalid()
      try { text = new TextDecoder('utf-8', { fatal: true }).decode(data) }
      catch { text = new TextDecoder('gb18030', { fatal: verifyText }).decode(data) }
    }
  } catch { throw invalid() }
  if (verifyText && /[\u0000-\u0008\u000B\u000C\u000E-\u001F\u007F-\u009F\uFFFD]/u.test(text)) throw invalid()
  return text
}
