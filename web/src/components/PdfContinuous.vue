<script setup lang="ts">
import { nextTick, onBeforeUnmount, onMounted, ref } from 'vue'
import type { PDFDocumentProxy, RenderTask } from 'pdfjs-dist'

const props = defineProps<{ pdf: PDFDocumentProxy }>()
const scroll = ref<HTMLElement>()
const page = ref(1), selectedPage = ref<number | string>(1)
const ratios = ref<Record<number, number>>({})
const defaultRatio = ref(.707)
const failed = ref<Record<number, boolean>>({})
const rendered = ref<Record<number, boolean>>({})
const pages = props.pdf.numPages
const tasks = new Map<number, RenderTask>()
const pending = new Map<number, number>()
const live = new Set<number>()
let observer: IntersectionObserver | undefined, resize: ResizeObserver | undefined
let frame = 0, generation = 0, width = 0, active = true
let forcedPage = 0

function elements() { return scroll.value?.firstElementChild?.children }
function locate(n: number) { return elements()?.[n - 1] as HTMLElement | undefined }
function clear(n: number) {
  pending.delete(n)
  tasks.get(n)?.cancel()
  tasks.delete(n)
  delete rendered.value[n]
  const canvas = locate(n)?.querySelector('canvas')
  if (canvas) { canvas.width = 0; canvas.height = 0 }
}
async function draw(n: number) {
  if (!active || !live.has(n) || pending.has(n) || rendered.value[n] || failed.value[n] || !width) return
  const token = ++generation
  pending.set(n, token)
  const current = () => active && pending.get(n) === token && live.has(n)
  let pdfPage
  try {
    pdfPage = await props.pdf.getPage(n)
    if (!current()) return
    const natural = pdfPage.getViewport({ scale: 1 })
    if (!natural.width || !natural.height) throw new Error('Invalid page size')
    if (n === 1 && !ratios.value[n]) defaultRatio.value = natural.width / natural.height
    ratios.value[n] = natural.width / natural.height
    await nextTick()
    const target = locate(n)?.querySelector('canvas')
    if (!current() || !target) return
    const scale = Math.min(width / natural.width * Math.min(window.devicePixelRatio || 1, 2),
      2200 / Math.max(natural.width, natural.height))
    const viewport = pdfPage.getViewport({ scale })
    target.width = Math.max(1, Math.floor(viewport.width))
    target.height = Math.max(1, Math.floor(viewport.height))
    const task = pdfPage.render({ canvas: target, viewport, annotationMode: 0 })
    tasks.set(n, task)
    await task.promise
    if (current()) rendered.value[n] = true
  } catch {
    if (current()) failed.value[n] = true
  } finally {
    if (pending.get(n) === token) { pending.delete(n); tasks.delete(n); pdfPage?.cleanup() }
  }
}
function renderAround() {
  // Keep at most seven canvases alive; every page retains its scroll position.
  const next = new Set<number>()
  for (let n = Math.max(1, page.value - 2); n <= Math.min(pages, page.value + 4); n++) next.add(n)
  for (const n of live) if (!next.has(n)) clear(n)
  live.clear()
  for (const n of next) live.add(n)
  for (const n of [...live].sort((a, b) => Math.abs(a - page.value) - Math.abs(b - page.value))) void draw(n)
}
function updatePage() {
  frame = 0
  const root = scroll.value
  if (!root) return
  const bottom = root.scrollHeight - root.clientHeight - root.scrollTop <= 2
  const top = root.getBoundingClientRect().top + Math.min(root.clientHeight * .2, 100)
  let low = 1, high = pages
  while (low < high) {
    const middle = Math.floor((low + high) / 2)
    if ((locate(middle)?.getBoundingClientRect().bottom ?? 0) < top) low = middle + 1
    else high = middle
  }
  const n = forcedPage || (bottom && root.scrollTop > 2 ? pages : low)
  if (page.value !== n) { page.value = n; selectedPage.value = n }
  renderAround()
}
function queueUpdate() { if (!frame) frame = requestAnimationFrame(updatePage) }
function jump(value: number | string) {
  const n = Math.max(1, Math.min(pages, Math.trunc(Number(value)) || 1))
  const root = scroll.value, target = locate(n)
  if (!root || !target) return
  page.value = n; selectedPage.value = n; forcedPage = n
  root.scrollTop += target.getBoundingClientRect().top - root.getBoundingClientRect().top - 8
  renderAround()
}
function userScroll() { forcedPage = 0; queueUpdate() }

onMounted(() => {
  const root = scroll.value!
  const track = root.firstElementChild!
  width = track.clientWidth
  resize = new ResizeObserver(() => {
    if (width !== track.clientWidth) {
      width = track.clientWidth
      for (const n of live) clear(n)
      if (forcedPage) jump(forcedPage)
    }
    queueUpdate()
  })
  resize.observe(track)
  observer = new IntersectionObserver(queueUpdate, { root })
  for (const el of track.children) observer.observe(el)
  renderAround()
})
onBeforeUnmount(() => {
  active = false
  observer?.disconnect()
  resize?.disconnect()
  if (frame) cancelAnimationFrame(frame)
  for (const task of tasks.values()) task.cancel()
})
</script>

<template>
  <div class="pdf-toolbar">
    <button class="btn btn-sm" type="button" :disabled="page <= 1" @click="jump(page - 1)">上一页</button>
    <label><input v-model.number="selectedPage" type="number" :min="1" :max="pages" aria-label="PDF 页码"
      @change="jump(selectedPage)" @keydown.enter.prevent="jump(selectedPage)" /> / {{ pages }}</label>
    <button class="btn btn-sm" type="button" :disabled="page >= pages" @click="jump(page + 1)">下一页</button>
  </div>
  <div ref="scroll" class="pdf-scroll" tabindex="0" aria-label="PDF 连续滚动阅读区"
    @scroll.passive="queueUpdate" @wheel.passive="userScroll" @touchmove.passive="userScroll" @pointerdown="userScroll"
    @keydown="userScroll">
    <div class="pdf-track">
      <section v-for="n in pages" :key="n" class="pdf-page" :data-page="n" :style="{ aspectRatio: ratios[n] || defaultRatio }"
        :aria-label="`PDF 第 ${n} 页`">
        <canvas v-if="!failed[n]" v-show="rendered[n]" aria-hidden="true" />
        <span v-if="failed[n]" class="pdf-placeholder" role="status">第 {{ n }} 页无法渲染，可下载原件查看。</span>
        <span v-else-if="!rendered[n]" class="pdf-placeholder">第 {{ n }} 页</span>
      </section>
    </div>
  </div>
</template>

<style scoped>
.pdf-toolbar{display:flex;align-items:center;justify-content:center;gap:9px;padding:8px;border-bottom:1px solid var(--line);background:var(--sunken);flex:none}
.pdf-toolbar label{white-space:nowrap;font-size:12px}.pdf-toolbar input{width:64px;border:1px solid var(--line);border-radius:5px;padding:5px;background:var(--surface);color:inherit}
.pdf-scroll{flex:1;min-height:0;overflow:auto;overscroll-behavior:contain;background:var(--canvas);padding:12px 16px 22px;scrollbar-gutter:stable}
.pdf-track{width:min(100%,850px);margin:0 auto;display:grid;gap:14px}
.pdf-page{position:relative;background:white;box-shadow:var(--shadow);overflow:hidden}
.pdf-page canvas{display:block;width:100%;height:100%;position:absolute;inset:0}
.pdf-placeholder{position:absolute;inset:0;display:grid;place-items:center;color:var(--ink-2);font-size:13px;text-align:center}
@media(max-width:480px){.pdf-scroll{padding:8px 8px 16px}.pdf-track{gap:9px}}
</style>
