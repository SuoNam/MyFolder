<script setup lang="ts">
import { onBeforeUnmount, onMounted, ref, shallowRef } from 'vue'
import type { PDFDocumentLoadingTask, PDFDocumentProxy } from 'pdfjs-dist'
import { readFilePreview, type FileEntry, type FileScope } from '@/api'
import { CONVERTED_PDF_LIMIT, decodePreviewText, PDF_ASSET_PATH, previewFormat, previewLabels, previewLimit } from '../lib/file-preview'
import Icon from './Icon.vue'
import PdfContinuous from './PdfContinuous.vue'

const props = defineProps<{ item: FileEntry; scope: FileScope; downloading: boolean; downloadError: string }>()
const emit = defineEmits<{ close: []; download: [] }>()
const dialog = ref<HTMLDialogElement>()
const state = ref<'loading' | 'ready' | 'error'>('loading')
const error = ref('')
const imageUrl = ref('')
const content = ref('')
const format = previewFormat(props.item.name)!
const zoom = ref(1)
const abort = new AbortController()
const title = previewLabels[format.kind]
let active = true
let docxWorker: Worker | undefined
let pdfWorker: Worker | undefined
const pdf = shallowRef<PDFDocumentProxy>()
let loadingTask: PDFDocumentLoadingTask | undefined

function fail(message: string) {
  if (!active) return
  error.value = message
  state.value = 'error'
}
function close() { dialog.value?.close() }
function release() {
  if (!active) return
  active = false
  abort.abort()
  docxWorker?.terminate()
  void loadingTask?.destroy().catch(() => {}).finally(() => pdfWorker?.terminate())
  if (!loadingTask) pdfWorker?.terminate()
  if (imageUrl.value) URL.revokeObjectURL(imageUrl.value)
}
onBeforeUnmount(release)

async function load() {
  try {
    if ((props.item.size ?? 0) > previewLimit[format.kind]) throw new Error('文件超过预览大小限制，请下载后打开。')
    const office = format.kind === 'office'
    const bytes = await readFilePreview(props.item.path, props.scope, office ? CONVERTED_PDF_LIMIT : previewLimit[format.kind], abort.signal, office)
    if (!active) return
    if (format.kind === 'image') {
      imageUrl.value = URL.createObjectURL(new Blob([bytes], { type: format.mime }))
      return
    }
    if (format.kind === 'text') {
      content.value = decodePreviewText(bytes, format.verifyText)
      state.value = 'ready'
      return
    }
    if (format.kind === 'word') {
      const { default: purify } = await import('dompurify')
      if (!active) return
      const worker = docxWorker = new Worker(new URL('../lib/docx-preview.worker.ts', import.meta.url), { type: 'module' })
      const timer = window.setTimeout(() => { worker.terminate(); fail('Word 预览处理超时，请下载后打开。') }, 15000)
      abort.signal.addEventListener('abort', () => window.clearTimeout(timer), { once: true })
      worker.onmessage = (event: MessageEvent<{ html?: string; error?: string }>) => {
        window.clearTimeout(timer)
        worker.terminate()
        if (!active) return
        if (event.data.error) { fail(event.data.error); return }
        // Strip links, arbitrary URLs, and active markup before mounting output.
        const cleaned = purify.sanitize(event.data.html || '', {
          ALLOWED_TAGS: ['p', 'br', 'strong', 'em', 'b', 'i', 'u', 's', 'h1', 'h2', 'h3', 'h4', 'h5', 'h6', 'ul', 'ol', 'li', 'table', 'thead', 'tbody', 'tfoot', 'tr', 'td', 'th', 'blockquote', 'sup', 'sub', 'img'],
          ALLOWED_ATTR: ['src', 'alt', 'colspan', 'rowspan'], ALLOW_DATA_ATTR: false, ALLOW_ARIA_ATTR: false,
          ALLOWED_URI_REGEXP: /^data:image\/(?:png|jpeg|gif|webp|bmp);base64,/i,
          RETURN_DOM_FRAGMENT: true,
        })
        for (const image of cleaned.querySelectorAll('img')) {
          if (!/^data:image\/(?:png|jpeg|gif|webp|bmp);base64,[A-Za-z0-9+/=]+$/i.test(image.getAttribute('src') || '')) image.remove()
        }
        const container = document.createElement('div')
        container.append(cleaned)
        content.value = container.innerHTML
        state.value = 'ready'
      }
      worker.onerror = () => { window.clearTimeout(timer); worker.terminate(); fail('无法解析此 Word 文档。') }
      worker.postMessage(bytes.buffer, [bytes.buffer])
      return
    }
    const [{ getDocument, PDFWorker }, { default: PdfPort }] = await Promise.all([
      import('pdfjs-dist'), import('pdfjs-dist/build/pdf.worker.min.mjs?worker'),
    ])
    if (!active) return
    pdfWorker = new PdfPort()
    const root = new URL(import.meta.env.BASE_URL + PDF_ASSET_PATH, document.baseURI).href
    loadingTask = getDocument({
      data: bytes, worker: PDFWorker.create({ port: pdfWorker }),
      cMapUrl: root + 'cmaps/', standardFontDataUrl: root + 'standard_fonts/', wasmUrl: root + 'wasm/',
      enableXfa: false, maxImageSize: 16_000_000, canvasMaxAreaInBytes: 64 * 1024 ** 2,
    })
    loadingTask.onPassword = () => {
      fail('此 PDF 需要密码，请下载后打开。')
      void loadingTask?.destroy().catch(() => {}).finally(() => pdfWorker?.terminate())
    }
    pdf.value = await loadingTask.promise
    if (!active) return
    state.value = 'ready'
  } catch (err) {
    if (state.value !== 'error') fail(err instanceof Error ? err.message : '无法预览此文件。')
  }
}
onMounted(() => { dialog.value?.showModal(); void load() })
</script>

<template>
  <dialog ref="dialog" class="file-preview" aria-labelledby="file-preview-title" @close="emit('close')">
    <header class="preview-header">
      <span class="preview-mark"><Icon :name="format.kind === 'image' ? 'image' : 'file'" /></span>
      <div class="preview-name"><p class="eyebrow">{{ title }}</p><h2 id="file-preview-title">{{ item.name }}</h2></div>
      <button class="btn btn-sm" type="button" :disabled="downloading" @click="emit('download')"><Icon name="download" />{{ downloading ? '下载中…' : '下载' }}</button>
      <button class="btn btn-quiet preview-close" type="button" aria-label="关闭预览" autofocus @click="close"><Icon name="x" /></button>
    </header>
    <p v-if="format.kind === 'office' && state === 'ready'" class="preview-layout-note">静态预览，动画、音视频和部分排版可能与原件不同。</p>
    <PdfContinuous v-if="pdf && state === 'ready'" :pdf="pdf" />
    <div v-if="format.kind === 'image' && state === 'ready'" class="preview-toolbar">
      <button class="btn btn-sm" type="button" :disabled="zoom <= 0.5" @click="zoom = Math.max(.5, zoom - .25)">缩小</button>
      <button class="btn btn-sm" type="button" @click="zoom = 1">{{ Math.round(zoom * 100) }}%</button>
      <button class="btn btn-sm" type="button" :disabled="zoom >= 3" @click="zoom = Math.min(3, zoom + .25)">放大</button>
    </div>
    <div v-if="!pdf || state !== 'ready'" class="preview-body">
      <p v-if="downloadError && state === 'ready'" class="preview-state" role="alert">{{ downloadError }}</p>
      <p v-if="state === 'loading'" class="preview-state" role="status">正在读取文件…</p>
      <p v-if="state === 'error'" class="preview-state" role="alert">{{ error }}</p>
      <img v-if="imageUrl && state !== 'error'" v-show="state === 'ready'" class="preview-image"
        :style="{ maxWidth: (zoom * 100) + '%' }" :src="imageUrl" :alt="item.name"
        @load="state = 'ready'" @error="fail('无法识别此图片，请下载后打开。')" />
      <article v-if="format.kind === 'word' && state === 'ready'" class="preview-document">
        <p class="preview-layout-note">内容预览，排版可能与 Word 原件不同。</p>
        <div v-if="content" v-html="content" />
        <p v-else>没有可预览的正文。</p>
      </article>
      <pre v-if="format.kind === 'text' && state === 'ready'" class="preview-text">{{ content || '空文件' }}</pre>
    </div>
  </dialog>
</template>

<style scoped>
.file-preview{width:min(1050px,calc(100% - 28px));height:min(800px,calc(100dvh - 28px));max-width:none;max-height:none;padding:0;border:1px solid var(--line);border-radius:14px;background:var(--surface);color:var(--ink);box-shadow:0 24px 70px #0e211a38}
.file-preview[open]{display:flex;flex-direction:column;overflow:hidden}.file-preview::backdrop{background:#12241e88}
.preview-header{display:flex;align-items:center;gap:10px;padding:12px 16px;border-bottom:1px solid var(--line)}.preview-mark{display:grid;place-items:center;flex:0 0 36px;height:36px;border-radius:9px;color:var(--signal-deep);background:var(--signal-wash)}.preview-name{flex:1;min-width:0}.preview-name h2{font-size:15px;margin:3px 0 0;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}.preview-name p{margin:0}.preview-close{padding:8px;flex:none}.preview-header > .btn{flex:none}
.preview-toolbar{display:flex;align-items:center;justify-content:center;flex-wrap:wrap;gap:9px;padding:8px;border-bottom:1px solid var(--line);background:var(--sunken)}.preview-page{white-space:nowrap;font-size:12px}.preview-page input{width:56px;border:1px solid var(--line);border-radius:5px;padding:5px;background:var(--surface);color:inherit}
.preview-body{flex:1;min-height:0;overflow:auto;padding:16px;background:var(--canvas)}.preview-state{margin:26px auto;text-align:center;color:var(--ink-2);font-size:14px;overflow-wrap:anywhere}.preview-state[role=alert]{color:var(--alert)}
.preview-image,.preview-pdf{display:block;margin:0 auto;height:auto}.preview-pdf{max-width:100%;background:#fff;box-shadow:var(--shadow)}
.preview-document,.preview-text{max-width:820px;margin:0 auto;padding:clamp(13px,3vw,26px);background:var(--surface);border-radius:9px;line-height:1.7;overflow-wrap:anywhere;box-shadow:var(--shadow)}.preview-text{white-space:pre-wrap;font:13px/1.65 var(--data)}.preview-layout-note{font-size:12px;color:var(--ink-2);margin:0 0 16px;padding-bottom:10px;border-bottom:1px solid var(--line)}
.preview-document :deep(img){max-width:100%;height:auto}.preview-document :deep(table){border-collapse:collapse;max-width:100%}.preview-document :deep(td),.preview-document :deep(th){border:1px solid var(--line);padding:5px 8px}
.preview-document :deep(table){display:block;overflow:auto}
@media(max-width:480px){.preview-header{padding:9px 10px;gap:7px}.preview-mark{display:none}.preview-body{padding:10px}}
</style>
