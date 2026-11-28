<script setup lang="ts">
import { onMounted, onUnmounted, ref, watch } from 'vue'
import { getDeviceReport, toApiError, type DevicePerceptionReport } from '@/api'
import { RESOURCE_MODULES, resourceFreshness, type ResourceFreshness } from '@/lib/reportFreshness'
const props = defineProps<{ deviceId: string }>()
const report = ref<DevicePerceptionReport | null>(null)
const error = ref('')
const busy = ref(false)
const now = ref(Date.now())
const liveSamples = ref<Partial<Record<(typeof RESOURCE_MODULES)[number], ResourceFreshness>>>({})
let controller: AbortController | null = null
let generation = 0
let timer: ReturnType<typeof setInterval> | undefined
let clock: ReturnType<typeof setInterval> | undefined
function object(value: unknown): Record<string, unknown> {
  return value !== null && typeof value === 'object' && !Array.isArray(value) ? value as Record<string, unknown> : {}
}
function rows(value: unknown): Record<string, unknown>[] {
  return Array.isArray(value) ? value.filter(row => row !== null && typeof row === 'object' && !Array.isArray(row)).map(object) : []
}
function moduleData(name: string) { return report.value?.data.modules[name]?.data ?? {} }
function state(name: string) {
  const module = report.value?.data.modules[name]
  if (!module) return 'UNKNOWN'
  if (name === 'resources' || name === 'network') {
    const sample = liveSamples.value[name]
    if (!sample) return 'UNKNOWN'
    if (now.value > sample.deadline) return 'STALE'
    return module.state === 'PARTIAL' || (name === 'resources' && Array.isArray(module.data.issues) && module.data.issues.length > 0)
      || (name === 'network' && module.data.truncated === true) ? 'PARTIAL' : 'AVAILABLE'
  }
  const age = now.value - Date.parse(module.observedAt)
  return module.state !== 'UNKNOWN' && (age > module.ttlMs || age < -60_000) ? 'STALE' : module.state
}
const labels: Record<string, string> = { AVAILABLE: '有效', PARTIAL: '部分数据', UNKNOWN: '未知/未采集', STALE: '已过期' }
function percent(value: unknown) { return typeof value === 'number' && Number.isFinite(value) ? `${value.toFixed(1)}%` : '未知/预热中' }
function rate(value: unknown) {
  const n = object(value).value
  return typeof n === 'number' && Number.isFinite(n) ? `${(n / 1024).toFixed(1)} KiB/s` : '未知/预热中'
}
async function refresh() {
  if (!props.deviceId || busy.value) return
  const selected = props.deviceId, current = ++generation
  controller?.abort(); controller = new AbortController(); busy.value = true
  try {
    const result = await getDeviceReport(selected, controller.signal)
    if (current !== generation || selected !== props.deviceId) return
    for (const name of RESOURCE_MODULES) {
      liveSamples.value[name] = resourceFreshness(result.data.modules[name], result.data.generatedAt,
        result.receivedAt, liveSamples.value[name])
    }
    report.value = result; error.value = ''
  } catch (cause) {
    if (current !== generation || selected !== props.deviceId) return
    const failure = toApiError(cause)
    error.value = failure.code === 'DEVICE_REPORT_NOT_FOUND' ? '设备尚未共享感知报告；请在客户端“本机感知 → 报告/共享”中开启。' : failure.message
  } finally { if (current === generation) busy.value = false }
}
function softwareAvailability(item: Record<string, unknown>) {
  if (item.presence === 'MISSING') return '软件已缺失'
  const reason = String(item.availabilityReason ?? '')
  if (['ENTRY_VERIFIED', 'ENTRY_MISSING', 'NO_VERIFIABLE_ENTRY'].includes(reason)) return '尚未运行检测'
  const checked = typeof item.checkedAt === 'string' ? Date.parse(item.checkedAt) : NaN
  const ttl = reason.startsWith('AI_') ? 12 * 60 * 60 * 1000 : 300_000
  const fresh = Number.isFinite(checked) && now.value - checked <= ttl && now.value - checked >= -60_000
  if (item.availability === 'STALE' || (Number.isFinite(checked) && !fresh)) return '待重新检测'
  if (fresh && item.availability === 'AVAILABLE') return '运行检测通过'
  const reasons: Record<string, string> = {
    AI_RUN_CRASHED: '诊断异常退出', AI_RUN_TIMEOUT: '诊断超时', AI_RUN_NONZERO: '诊断返回错误',
    AI_RUN_START_FAILED: '诊断程序启动失败', AI_RUN_NO_OUTPUT: '诊断未产生输出', AI_PROGRAM_NOT_FOUND: '未找到所选程序',
    AI_RUN_REJECTED: '检测请求被拒绝', AI_NO_RUN_REQUESTED: 'AI 未选定检测方式',
    AI_TOOL_REQUEST_INVALID: '模型工具请求格式异常，本轮检测未完成',
    AI_FILES_PRESENT: '关键文件检查通过', AI_FILES_ISSUES: '关键文件缺失或异常', AI_FILES_UNVERIFIED: '没有足够的文件证据',
    AI_FILE_CANDIDATES_UNCONFIRMED: '候选文件未核实，不能判断软件缺失',
    AI_FILES_NO_RECORDED_PATH: '未找到安装路径', AI_FILES_DIRECTORY_UNAVAILABLE: '安装目录不可访问',
    AI_FILES_PATH_BLOCKED: '已登记文件不在安全检查范围', AI_FILES_NO_KEY_FILES: '未找到可检查的关键文件',
    AI_COMPONENT_DESKTOP_FILES_PRESENT: '.NET 桌面运行库文件已核对',
    AI_COMPONENT_DESKTOP_FILES_INCOMPLETE: '运行库目录存在，关键文件缺失或不匹配',
    AI_COMPONENT_VC_SHARED_FOUND: '共享运行库版本匹配，子包未单独验证',
    AI_COMPONENT_VC_SHARED_NEWER: '找到较新共享运行库，原子包未验证',
    AI_COMPONENT_VERSION_NOT_FOUND: '未核实对应版本和架构的运行库',
  }
  if (fresh && reasons[reason]) return reasons[reason]
  if (fresh && item.availability === 'UNAVAILABLE') return '运行检测失败'
  return fresh ? '无法确认' : '尚未运行检测'
}
watch(() => props.deviceId, () => {
  ++generation; controller?.abort(); busy.value = false; report.value = null; error.value = ''
  liveSamples.value = {}
  void refresh()
}, { immediate: true })
onMounted(() => {
  timer = setInterval(() => { if (!document.hidden) void refresh() }, 15_000)
  clock = setInterval(() => { now.value = Date.now() }, 1000)
})
onUnmounted(() => { ++generation; controller?.abort(); clearInterval(timer); clearInterval(clock) })
</script>

<template>
  <section class="card perception-card">
    <div class="card-head"><h3 class="h3">设备感知报告</h3><div class="spacer" />
      <button class="btn btn-sm" :disabled="!deviceId || busy" @click="refresh">{{ busy ? '读取中…' : '刷新' }}</button>
    </div>
    <div class="card-pad perception-body">
      <p v-if="!deviceId" class="sub">请先选择设备。</p>
      <p v-if="error" class="sub" role="status">{{ error }}<span v-if="report"> 当前保留上次数据，请注意时效。</span></p>
      <template v-if="report">
        <p>{{ report.data.summary }}</p>
        <p class="sub">修订 {{ report.revision }} · 服务器接收 {{ new Date(report.receivedAt).toLocaleString() }} · 软件业务能力与下方工具接口能力分别显示</p>
        <div class="perception-grid">
          <article v-for="[key, title] in [['system', '系统画像'], ['software', '软件目录'], ['resources', '动态资源'], ['network', '网络环境'], ['capabilities', '软件业务能力']]" :key="key">
            <div class="perception-module-head"><strong>{{ title }}</strong><span :class="['perception-state', state(key).toLowerCase()]">{{ labels[state(key)] ?? state(key) }}</span></div>
            <p v-if="key === 'system'">{{ moduleData(key).osName ?? '未知' }} · {{ moduleData(key).architecture ?? '未知' }}</p>
            <p v-if="key === 'software'">{{ moduleData(key).recordCount ?? 0 }} 条记录 <span v-if="moduleData(key).registeredOnly">（仅安装记录）</span> <span v-if="moduleData(key).truncated">· 已上报 {{ rows(moduleData(key).records).length }} 条明细</span></p>
            <p v-if="key === 'resources'">CPU {{ percent(object(moduleData(key).cpu).value) }} · 内存 {{ percent(object(moduleData(key).memory).usedPercent) }}</p>
            <p v-if="key === 'network'">{{ moduleData(key).interfaceCount ?? 0 }} 个网卡；吞吐不是测速</p>
            <p v-if="key === 'capabilities'">{{ moduleData(key).recordCount ?? 0 }} 条已描述的软件能力</p>
            <small>观测 {{ report.data.modules[key]?.observedAt ? new Date(report.data.modules[key]!.observedAt).toLocaleString() : '尚无' }}</small>
          </article>
        </div>
        <p v-if="state('system') === 'UNKNOWN' || state('software') === 'UNKNOWN'" class="sub">
          请在设备客户端的「本机感知 → 软件发现」点「开始发现」。允许目录留空即可采集安装记录，无需扫盘。完成后等待客户端上报。
        </p>
        <div v-if="rows(moduleData('capabilities').records).length" class="perception-table-wrap">
          <table class="table"><thead><tr><th>软件业务能力</th><th>用途与内部结构描述</th></tr></thead><tbody>
            <tr v-for="(item, index) in rows(moduleData('capabilities').records)" :key="String(item.id ?? index)">
              <td>{{ item.name }}</td><td>{{ item.description }}<small v-if="item.inferredPurpose"><br />用途推断：{{ item.inferredPurpose }}</small></td>
            </tr>
          </tbody></table>
        </div>
        <p class="sub">仅终端工具运行诊断；桌面软件、插件及类型不明的软件只检查关键文件，不启动程序。文件检查不等于运行验证或官方校验和验证。</p>
        <div class="perception-table-wrap" v-if="rows(moduleData('software').records).length">
          <table class="table"><thead><tr><th>软件</th><th>版本</th><th>发现依据</th><th>存在状态</th><th>可用性</th></tr></thead><tbody>
            <tr v-for="(item, index) in rows(moduleData('software').records)" :key="String(item.softwareId ?? index)">
              <td>{{ item.name }}</td><td>{{ item.version || '未知' }}</td><td>{{ item.discoveryState === 'REGISTERED' ? '安装记录' : '待识别候选' }}</td><td>{{ item.presence === 'OBSERVED' ? '已发现' : item.presence === 'MISSING' ? '已缺失' : '未确认' }}</td><td>{{ softwareAvailability(item) }}</td>
            </tr>
          </tbody></table>
        </div>
        <div v-if="rows(moduleData('network').interfaces).length" class="perception-network">
          <div v-for="(item, index) in rows(moduleData('network').interfaces)" :key="String(item.id ?? index)">
            <strong>{{ item.name }}</strong><span>{{ item.type }} · ↓{{ rate(item.receiveRate) }} ↑{{ rate(item.sendRate) }}</span>
          </div>
        </div>
        <p class="sub">安装路径、扫描范围和文件正文不在报告内。{{ report.data.privacy.includeNetworkAddresses ? '设备已选择共享网络地址。' : '网络地址未共享。' }}</p>
      </template>
    </div>
  </section>
</template>
<style scoped>
.perception-body{display:grid;gap:14px}.perception-body p{margin:0}.perception-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(200px,1fr));gap:10px}.perception-grid article{padding:14px;border:1px solid var(--line,#dbe5df);border-radius:8px;display:grid;gap:8px}.perception-module-head{display:flex;gap:8px;align-items:center;justify-content:space-between}.perception-state{font-size:11px;padding:3px 7px;border-radius:5px;background:#edf2ef;color:#50685e}.perception-state.available{background:#e5f5ee;color:#14724f}.perception-state.partial{background:#fbf0e0;color:#8b581d}.perception-state.stale{background:#fbebe9;color:#ad443b}.perception-grid small{color:#75897f}.perception-table-wrap{max-height:320px;overflow:auto}.perception-network{display:grid;gap:8px}.perception-network>div{display:flex;justify-content:space-between;gap:12px;flex-wrap:wrap;padding:8px 0;border-bottom:1px solid #eaf1ed}
</style>
