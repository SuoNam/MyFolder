<script setup lang="ts">
import { computed, onMounted, onUnmounted, ref, watch } from 'vue'
import NoticeBanner from '@/components/NoticeBanner.vue'
import DevicePerceptionPanel from '@/components/DevicePerceptionPanel.vue'
import { useDevicesStore } from '@/stores/devices'
import { formatWhen } from '@/lib/format'
import {
  approveAgentTask,
  cancelAgentTask,
  createAuthoritySession,
  createEchoTask,
  createProfileTask,
  createTerminalTask,
  createProcessListTask,
  createProcessStartTask,
  createProcessTerminateTask,
  createServiceListTask,
  createServiceControlTask,
  createDesktopOpenTask,
  createDesktopObservationTask,
  createBuildEnvironmentTask,
  createBuildTask,
  createArtifactManifestTask,
  createArtifactSendTask,
  createApplicationPackageTask,
  createApplicationUninstallTask,
  createWorkspaceAuthorizeTask,
  createWorkspaceRevokeTask,
  createWorkspaceListTask,
  createWorkspaceLockAcquireTask,
  createWorkspaceLockReleaseTask,
  createWorkspaceLockListTask,
  createFileListTask,
  createFileReadTask,
  createFileHashTask,
  createFileSearchTask,
  createFileWriteTask,
  createFileApplyPatchTask,
  createFileMkdirTask,
  createFileCopyTask,
  createFileMoveTask,
  createFileDeleteTask,
  createGitStatusTask,
  createGitDiffTask,
  createGitLogTask,
  createGitBranchTask,
  createGitCommitTask,
  getAgentTaskEvents,
  getAgentCapabilities,
  getAgentProfile,
  listAuthoritySessions,
  listAgentTasks,
  retryAgentTask,
  revokeAuthoritySession,
  toApiError,
  type AgentTask,
  type AgentTaskEvent,
  type AgentTaskState,
  type AgentCapability,
  type AgentProfile,
  type AgentProcess,
  type AgentService,
  type AgentDesktopWindow,
  type AgentDesktopDisplay,
  type DesktopKey,
  type DesktopMouseKind,
  type AgentBuildTool,
  type AgentBuildToolName,
  type AgentBuildSystem,
  type AgentArtifact,
  type AgentWorkspace,
  type AgentWorkspaceLock,
  type AgentFileEntry,
  type AgentFileSearchResult,
  type AgentGitStatusEntry,
  type AgentGitCommit,
  type AuthorityPreset,
  type AuthoritySession,
} from '@/api'

const props = defineProps<{ deviceId: string }>()
const devices = useDevicesStore()
const device = computed(() => devices.peers.find((item) => item.deviceId === props.deviceId))
const tasks = ref<AgentTask[]>([])
const events = ref<AgentTaskEvent[]>([])
const authoritySessions = ref<AuthoritySession[]>([])
const agentProfile = ref<AgentProfile | null>(null)
const agentCapabilities = ref<AgentCapability[]>([])
const selectedDevice = computed(() => device.value?.deviceId ?? '')
const selectedTaskId = ref('')
const echoMessage = ref('MyFolder v2 Agent 已连接')
const terminalShell = ref<'AUTO' | 'POWERSHELL' | 'CMD' | 'BASH' | 'SH'>('AUTO')
const executionKind = ref<'SHELL' | 'PROGRAM'>('SHELL')
const terminalCommand = ref('whoami')
const terminalWorkingDirectory = ref('')
const terminalTimeoutSeconds = ref(60)
const processProgram = ref('')
const processArguments = ref('')
const processWaitForExit = ref(true)
const processFilter = ref('')
const serviceQuery = ref('')
const serviceState = ref<'ALL' | 'RUNNING' | 'STOPPED' | 'FAILED' | 'START_PENDING' | 'STOP_PENDING' | 'PAUSED'>('ALL')
const serviceScope = ref<'SYSTEM' | 'USER'>('SYSTEM')
const desktopTargetType = ref<'FILE' | 'DIRECTORY' | 'URL'>('FILE')
const desktopTarget = ref('')
const desktopApplication = ref('')
const desktopArguments = ref('')
const desktopWorkingDirectory = ref('')
const windowQuery = ref('')
const controlName = ref('')
const controlAutomationId = ref('')
const clickClientX = ref<number | null>(null)
const clickClientY = ref<number | null>(null)
const desktopPlainText = ref('')
const desktopKey = ref<DesktopKey>('ENTER')
const desktopMouseKind = ref<DesktopMouseKind>('MOVE')
const desktopWheelSteps = ref(1)
const buildWorkingDirectory = ref('')
const buildSystem = ref<AgentBuildSystem>('CMAKE')
const buildProgram = ref('')
const buildArguments = ref('--build\nbuild')
const buildTimeoutSeconds = ref(600)
const artifactRootDirectory = ref('')
const artifactPaths = ref('')
const artifactIncludeSignature = ref(true)
const artifactRequireValidSignature = ref(false)
const artifactMaximumGiB = ref(100)
const artifactTargetDeviceId = ref('')
const artifactDestinationPath = ref('inbox/artifacts')
const applicationOperation = ref<'INSTALL' | 'REPAIR' | 'UNINSTALL'>('INSTALL')
const applicationPackagePath = ref('')
const applicationExpectedSha256 = ref('')
const applicationRequireValidSignature = ref(true)
const applicationPackageId = ref('')
const applicationWaitMinutes = ref(10)
const workspacePath = ref('')
const workspaceLabel = ref('')
const workspaceLockTtlSeconds = ref(300)
const selectedWorkspaceLockId = ref('')
const filePath = ref('')
const searchQuery = ref('')
const searchMode = ref<'NAME' | 'CONTENT' | 'BOTH'>('BOTH')
const fileEditContent = ref('')
const filePatch = ref('')
const fileDestination = ref('')
const fileOverwrite = ref(false)
const recursiveDelete = ref(false)
const gitRepository = ref('')
const gitStaged = ref(false)
const gitPaths = ref('')
const gitRef = ref('')
const gitBranchName = ref('')
const gitCommitMessage = ref('')
const gitCommitPaths = ref('')
const authorityPreset = ref<AuthorityPreset>('STANDARD')
const loading = ref(false)
const submitting = ref(false)
const error = ref('')
let timer: number | null = null

const selectedTask = computed(() => tasks.value.find((task) => task.taskId === selectedTaskId.value) ?? null)
const activeCount = computed(() => tasks.value.filter((task) => !terminal(task.state)).length)
const waitingCount = computed(() => tasks.value.filter((task) => task.state === 'WAITING_APPROVAL').length)
const succeededCount = computed(() => tasks.value.filter((task) => task.state === 'SUCCEEDED').length)
const desktopAgent = computed<Record<string, unknown>>(() => {
  const value = agentProfile.value?.profile?.desktopAgent
  return value && typeof value === 'object' ? value as Record<string, unknown> : {}
})
const selectedTerminalResult = computed<Record<string, unknown>>(() =>
  isExecutionCapability(selectedTask.value?.capability)
    ? (selectedTask.value.result
      ?? [...events.value].reverse().find((event) => terminal(event.state))?.data
      ?? {}) : {})
const terminalOutput = computed(() => {
  if (typeof selectedTerminalResult.value.output === 'string') {
    return selectedTerminalResult.value.output
  }
  if (typeof selectedTerminalResult.value.stdout === 'string'
      || typeof selectedTerminalResult.value.stderr === 'string') {
    return `${String(selectedTerminalResult.value.stdout ?? '')}${String(selectedTerminalResult.value.stderr ?? '')}`
  }
  return events.value
    .filter((event) => event.eventType === 'PROGRESS' && typeof event.data?.chunk === 'string')
    .map((event) => String(event.data.chunk)).join('')
})
const latestProcessListTask = computed(() => tasks.value.find((task) =>
  task.deviceId === selectedDevice.value && task.capability === 'process.list'
  && task.state === 'SUCCEEDED' && Array.isArray(task.result?.processes)))
const processes = computed<AgentProcess[]>(() =>
  (latestProcessListTask.value?.result?.processes as AgentProcess[] | undefined) ?? [])
function latestSuccessfulTask(capability: string) {
  return tasks.value.find((task) => task.deviceId === selectedDevice.value
    && task.capability === capability && task.state === 'SUCCEEDED')
}
const windowSnapshot = computed(() => latestSuccessfulTask('desktop.list_windows'))
const uiTreeSnapshot = computed(() => latestSuccessfulTask('ui.snapshot_tree'))
const uiTreeNodes = computed(() => (uiTreeSnapshot.value?.result?.nodes as Array<Record<string, unknown>> | undefined) ?? [])
const uiFindSnapshot = computed(() => latestSuccessfulTask('ui.find_controls'))
const uiFindMatches = computed(() => (uiFindSnapshot.value?.result?.matches as Array<Record<string, unknown>> | undefined) ?? [])
const desktopWindows = computed<AgentDesktopWindow[]>(() =>
  (windowSnapshot.value?.result?.windows as AgentDesktopWindow[] | undefined) ?? [])
const desktopDisplays = computed<AgentDesktopDisplay[]>(() =>
  (latestSuccessfulTask('desktop.list_displays')?.result?.displays as AgentDesktopDisplay[] | undefined) ?? [])
const displayCapture = computed(() => latestSuccessfulTask('desktop.capture_display')?.result)
const displayCaptureUrl = computed(() => {
  const encoded = displayCapture.value?.imageBase64
  return typeof encoded === 'string' && /^[A-Za-z0-9+/=]+$/.test(encoded)
    ? `data:image/jpeg;base64,${encoded}` : ''
})
function desktopCapabilityAvailable(name: string) {
  return !!selectedDevice.value && agentCapabilities.value.some((item) =>
    item.deviceId === selectedDevice.value && item.capability === name && item.available)
}
async function submitDesktopObservation(kind: 'displays' | 'capture' | 'windows' | 'activate' | 'state' | 'click' | 'mouse' | 'type' | 'key' | 'tree' | 'find',
  windowId?: string, state?: 'MINIMIZE' | 'MAXIMIZE' | 'RESTORE', displayId?: string) {
  const capability = kind === 'displays' ? 'desktop.list_displays'
    : kind === 'capture' ? 'desktop.capture_display'
    : kind === 'windows' ? 'desktop.list_windows'
      : kind === 'tree' ? 'ui.snapshot_tree'
      : kind === 'find' ? 'ui.find_controls'
      : kind === 'activate' ? 'desktop.activate_window'
        : kind === 'click' ? 'desktop.click_window'
          : kind === 'mouse' ? 'desktop.mouse_action'
          : kind === 'type' ? 'desktop.type_text'
            : kind === 'key' ? 'desktop.press_key' : 'desktop.set_window_state'
  if (!desktopCapabilityAvailable(capability)) return
  if (kind === 'find' && (!controlName.value.trim() && !controlAutomationId.value.trim())) {
    error.value = '请填写精确控件名称或 Automation ID'
    return
  }
  if ((kind === 'click' || kind === 'mouse') && (!Number.isInteger(clickClientX.value) || !Number.isInteger(clickClientY.value)
      || clickClientX.value === null || clickClientY.value === null
      || clickClientX.value < 0 || clickClientX.value > 16383 || clickClientY.value < 0 || clickClientY.value > 16383)) {
    error.value = '请填写目标窗口客户区内的整数 X/Y 坐标（0～16383）'
    return
  }
  if (kind === 'mouse' && desktopMouseKind.value === 'SCROLL'
      && (!Number.isInteger(desktopWheelSteps.value) || desktopWheelSteps.value < -3
          || desktopWheelSteps.value > 3 || desktopWheelSteps.value === 0)) {
    error.value = '滚轮步数必须是 -3～3 的非零整数'
    return
  }
  if (kind === 'type' && (!desktopPlainText.value || desktopPlainText.value.length > 256
      || /[\x00-\x1f\x7f-\x9f]/.test(desktopPlainText.value))) {
    error.value = '仅支持 1～256 个字符的普通文本，不支持换行和控制字符'
    return
  }
  submitting.value = true
  try {
    const task = await createDesktopObservationTask(selectedDevice.value, capability,
      kind === 'windows' ? { query: windowQuery.value, limit: 128 }
        : kind === 'capture' ? { displayId, maxWidth: 960 }
        : kind === 'tree' ? { windowId, maxDepth: 2, maxNodes: 48 }
        : kind === 'find' ? { windowId, name: controlName.value.trim(), automationId: controlAutomationId.value.trim(),
            maxDepth: 6, maxNodes: 192, maxMatches: 8 }
        : kind === 'activate' ? { windowId }
          : kind === 'click' ? { windowId, x: clickClientX.value!, y: clickClientY.value! }
            : kind === 'mouse' ? { windowId, kind: desktopMouseKind.value,
                x: clickClientX.value!, y: clickClientY.value!,
                ...(desktopMouseKind.value === 'SCROLL' ? { steps: desktopWheelSteps.value } : {}) }
            : kind === 'type' ? { windowId, text: desktopPlainText.value }
              : kind === 'key' ? { windowId, key: desktopKey.value }
          : kind === 'state' ? { windowId, state } : {})
    await refresh(); await loadEvents(task.taskId)
    if (kind === 'type') desktopPlainText.value = ''
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}
const workspaces = computed<AgentWorkspace[]>(() =>
  (latestSuccessfulTask('workspace.list')?.result?.workspaces as AgentWorkspace[] | undefined) ?? [])
const services = computed<AgentService[]>(() =>
  (latestSuccessfulTask('service.list')?.result?.services as AgentService[] | undefined) ?? [])
const buildTools = computed<AgentBuildTool[]>(() =>
  (latestSuccessfulTask('build.environment.snapshot')?.result?.tools as AgentBuildTool[] | undefined) ?? [])
const buildEnvironment = computed<Record<string, unknown>>(() =>
  latestSuccessfulTask('build.environment.snapshot')?.result ?? {})
const artifactManifest = computed<Record<string, unknown>>(() =>
  latestSuccessfulTask('artifact.manifest')?.result ?? {})
const artifacts = computed<AgentArtifact[]>(() =>
  (artifactManifest.value.artifacts as AgentArtifact[] | undefined) ?? [])
const artifactPathList = computed(() => artifactPaths.value.split(/\r?\n/)
  .map((value) => value.trim()).filter(Boolean))
const artifactTargetDevices = computed(() => devices.peers
  .filter((device) => device.deviceId !== selectedDevice.value))
const workspaceLocks = computed<AgentWorkspaceLock[]>(() =>
  (latestSuccessfulTask('workspace.lock.list')?.result?.locks as AgentWorkspaceLock[] | undefined) ?? [])
const fileEntries = computed<AgentFileEntry[]>(() =>
  (latestSuccessfulTask('file.list')?.result?.entries as AgentFileEntry[] | undefined) ?? [])
const fileListPath = computed(() => String(latestSuccessfulTask('file.list')?.result?.path ?? ''))
const fileReadResult = computed<Record<string, unknown>>(() =>
  latestSuccessfulTask('file.read')?.result ?? {})
const fileHashResult = computed<Record<string, unknown>>(() =>
  latestSuccessfulTask('file.hash')?.result ?? {})
const currentFileSha = computed(() => fileHashResult.value.path === filePath.value
  ? String(fileHashResult.value.sha256 ?? '') : '')
const searchResults = computed<AgentFileSearchResult[]>(() =>
  (latestSuccessfulTask('file.search')?.result?.results as AgentFileSearchResult[] | undefined) ?? [])
const gitStatusResult = computed<Record<string, unknown>>(() =>
  latestSuccessfulTask('git.status')?.result ?? {})
const gitStatusEntries = computed<AgentGitStatusEntry[]>(() =>
  (gitStatusResult.value.entries as AgentGitStatusEntry[] | undefined) ?? [])
const gitDiffResult = computed<Record<string, unknown>>(() =>
  latestSuccessfulTask('git.diff')?.result ?? {})
const gitCommits = computed<AgentGitCommit[]>(() =>
  (latestSuccessfulTask('git.log')?.result?.commits as AgentGitCommit[] | undefined) ?? [])
const currentGitHead = computed(() => gitCommits.value[0]?.hash ?? '')
const executionReady = computed(() => executionKind.value === 'SHELL'
  ? Boolean(terminalCommand.value.trim()) : Boolean(processProgram.value.trim()))
const fullAccessHarness = computed(() =>
  String(agentProfile.value?.profile?.authorityHarnessPolicy ?? '') === 'FULL_ACCESS'
  && String(agentProfile.value?.profile?.authorityActivationState ?? '') === 'ACTIVE')

watch(selectedDevice, () => {
  selectedWorkspaceLockId.value = ''
  agentProfile.value = null
  agentCapabilities.value = []
  tasks.value = []
  authoritySessions.value = []
  selectedTaskId.value = ''
  events.value = []
  void refresh()
}, { immediate: true })

async function loadAgentStatus() {
  if (!selectedDevice.value) {
    agentProfile.value = null
    agentCapabilities.value = []
    return
  }
  const deviceId = selectedDevice.value
  const [profileResult, capabilityResult] = await Promise.allSettled([
    getAgentProfile(deviceId), getAgentCapabilities(deviceId),
  ])
  if (deviceId !== selectedDevice.value) return
  agentProfile.value = profileResult.status === 'fulfilled' ? profileResult.value : null
  agentCapabilities.value = capabilityResult.status === 'fulfilled' ? capabilityResult.value : []
}

async function refresh() {
  const deviceId = selectedDevice.value
  if (!deviceId) return
  loading.value = true
  try {
    const [taskData, authorityData] = await Promise.all([
      listAgentTasks(deviceId, 100), listAuthoritySessions(deviceId, 50),
    ])
    if (deviceId !== selectedDevice.value) return
    tasks.value = taskData.filter((task) => task.deviceId === deviceId)
    authoritySessions.value = authorityData.filter((session) => session.deviceId === deviceId)
    await loadAgentStatus()
    error.value = ''
    if (selectedTaskId.value) await loadEvents(selectedTaskId.value)
  } catch (cause) {
    error.value = toApiError(cause).message
  } finally {
    loading.value = false
  }
}

async function loadEvents(taskId: string) {
  if (!selectedDevice.value) return
  if (selectedTaskId.value !== taskId) events.value = []
  selectedTaskId.value = taskId
  try {
    const data = await getAgentTaskEvents(taskId)
    if (selectedTaskId.value === taskId) events.value = data
  } catch (cause) {
    if (selectedTaskId.value === taskId) error.value = toApiError(cause).message
  }
}

async function submitEcho() {
  if (!selectedDevice.value || !echoMessage.value.trim()) return
  submitting.value = true
  try {
    const task = await createEchoTask(selectedDevice.value, echoMessage.value.trim())
    await refresh()
    await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function requestProfile() {
  if (!selectedDevice.value) return
  submitting.value = true
  try {
    const task = await createProfileTask(selectedDevice.value)
    await refresh()
    await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function submitExecution() {
  if (!selectedDevice.value || !executionReady.value) return
  submitting.value = true
  try {
    const timeoutMs = Math.max(1, Math.min(600, terminalTimeoutSeconds.value || 60)) * 1000
    const task = executionKind.value === 'SHELL'
      ? await createTerminalTask(selectedDevice.value, terminalCommand.value,
        terminalShell.value, terminalWorkingDirectory.value, timeoutMs)
      : await createProcessStartTask(selectedDevice.value, processProgram.value,
        processArguments.value.split('\n').map((value) => value.trim()).filter(Boolean),
        terminalWorkingDirectory.value, processWaitForExit.value, timeoutMs)
    await refresh()
    await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function queryProcesses() {
  if (!selectedDevice.value) return
  submitting.value = true
  try {
    const task = await createProcessListTask(selectedDevice.value, processFilter.value, 256)
    await refresh()
    await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function terminateProcess(process: AgentProcess, force: boolean) {
  if (!selectedDevice.value || process.current) return
  submitting.value = true
  try {
    const task = await createProcessTerminateTask(selectedDevice.value, process.pid, force)
    await refresh()
    await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function queryServices() {
  if (!selectedDevice.value) return
  submitting.value = true
  try {
    const task = await createServiceListTask(selectedDevice.value, serviceQuery.value,
      serviceState.value, serviceScope.value, 256)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function controlService(service: AgentService, action: 'START' | 'STOP' | 'RESTART') {
  if (!selectedDevice.value || service.protected) return
  submitting.value = true
  try {
    const task = await createServiceControlTask(selectedDevice.value, service.name,
      action, service.scope, 30_000)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

function serviceStateClass(state: string) {
  if (state === 'RUNNING') return 'chip-ok'
  if (state === 'FAILED') return 'chip-alert'
  if (state.endsWith('_PENDING')) return 'chip-relay'
  return 'chip-idle'
}

async function submitDesktopOpen() {
  if (!selectedDevice.value || !desktopTarget.value.trim()
      || (desktopApplication.value.trim() && !fullAccessHarness.value)) return
  submitting.value = true
  try {
    const task = await createDesktopOpenTask(selectedDevice.value, desktopTargetType.value,
      desktopTarget.value, desktopApplication.value,
      desktopArguments.value.split(/\r?\n/).map((value) => value.trim()).filter(Boolean),
      desktopWorkingDirectory.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

const environmentToolNames: AgentBuildToolName[] = [
  'GIT', 'CMAKE', 'NINJA', 'MAKE', 'MSBUILD', 'DOTNET', 'JAVA', 'JAVAC', 'NODE',
  'NPM', 'PYTHON', 'CARGO', 'RUSTC', 'GO', 'MAVEN', 'GRADLE', 'QMAKE',
]

async function snapshotBuildEnvironment() {
  if (!selectedDevice.value) return
  submitting.value = true
  try {
    const task = await createBuildEnvironmentTask(selectedDevice.value,
      buildWorkingDirectory.value, environmentToolNames, 3000)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function submitBuild() {
  if (!selectedDevice.value || !buildWorkingDirectory.value.trim()
      || (buildSystem.value === 'CUSTOM' && (!fullAccessHarness.value || !buildProgram.value.trim()))) return
  submitting.value = true
  try {
    const timeoutMs = Math.max(1, Math.min(3600, buildTimeoutSeconds.value || 600)) * 1000
    const task = await createBuildTask(selectedDevice.value, buildSystem.value,
      buildWorkingDirectory.value,
      buildArguments.value.split(/\r?\n/).map((value) => value.trim()).filter(Boolean),
      buildProgram.value, timeoutMs)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function createArtifactManifest() {
  const paths = artifactPathList.value
  if (!selectedDevice.value || !artifactRootDirectory.value.trim() || !paths.length) return
  submitting.value = true
  try {
    const maximumGiB = Math.max(1, Math.min(1024, artifactMaximumGiB.value || 100))
    const task = await createArtifactManifestTask(selectedDevice.value,
      artifactRootDirectory.value, paths, artifactIncludeSignature.value,
      artifactRequireValidSignature.value, maximumGiB * 1024 * 1024 * 1024)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function sendArtifacts() {
  const paths = artifactPathList.value
  if (!selectedDevice.value || !artifactRootDirectory.value.trim() || !paths.length
      || !artifactTargetDeviceId.value || !artifactDestinationPath.value.trim()) return
  submitting.value = true
  try {
    const maximumGiB = Math.max(1, Math.min(1024, artifactMaximumGiB.value || 100))
    const task = await createArtifactSendTask(selectedDevice.value,
      artifactRootDirectory.value, paths, artifactTargetDeviceId.value,
      artifactDestinationPath.value, '', artifactIncludeSignature.value,
      artifactRequireValidSignature.value, maximumGiB * 1024 * 1024 * 1024)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function submitApplicationOperation() {
  if (!selectedDevice.value) return
  const waitWarningMs = Math.max(1, Math.min(60, applicationWaitMinutes.value || 10)) * 60_000
  if (applicationOperation.value === 'UNINSTALL') {
    if (!applicationPackageId.value.trim()) return
  } else if (!applicationPackagePath.value.trim()
      || !/^[0-9a-f]{64}$/i.test(applicationExpectedSha256.value.trim())) return
  submitting.value = true
  try {
    const task = applicationOperation.value === 'UNINSTALL'
      ? await createApplicationUninstallTask(selectedDevice.value,
        applicationPackageId.value, waitWarningMs)
      : await createApplicationPackageTask(selectedDevice.value, applicationOperation.value,
        applicationPackagePath.value, applicationExpectedSha256.value,
        applicationRequireValidSignature.value, waitWarningMs)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

function artifactSignatureClass(status: string) {
  if (status === 'VALID') return 'chip-ok'
  if (status === 'INVALID' || status === 'UNSIGNED') return 'chip-alert'
  if (status === 'UNVERIFIED') return 'chip-relay'
  return 'chip-idle'
}

async function authorizeWorkspace() {
  if (!selectedDevice.value || !workspacePath.value.trim()) return
  submitting.value = true
  try {
    const task = await createWorkspaceAuthorizeTask(selectedDevice.value,
      workspacePath.value, workspaceLabel.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function listWorkspaces() {
  if (!selectedDevice.value) return
  submitting.value = true
  try {
    const task = await createWorkspaceListTask(selectedDevice.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function acquireWorkspaceLock(workspace: AgentWorkspace) {
  if (!selectedDevice.value) return
  submitting.value = true
  try {
    const task = await createWorkspaceLockAcquireTask(selectedDevice.value, [workspace.path],
      workspaceLockTtlSeconds.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function listWorkspaceLocks() {
  if (!selectedDevice.value) return
  submitting.value = true
  try {
    const task = await createWorkspaceLockListTask(selectedDevice.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function releaseWorkspaceLock(lock: AgentWorkspaceLock) {
  if (!selectedDevice.value) return
  submitting.value = true
  try {
    const task = await createWorkspaceLockReleaseTask(selectedDevice.value, lock.lockId)
    if (selectedWorkspaceLockId.value === lock.lockId) selectedWorkspaceLockId.value = ''
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function revokeWorkspace(workspace: AgentWorkspace) {
  if (!selectedDevice.value) return
  submitting.value = true
  try {
    const task = await createWorkspaceRevokeTask(selectedDevice.value, workspace.path)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function listFiles(path = filePath.value) {
  if (!selectedDevice.value || !path.trim()) return
  filePath.value = path
  submitting.value = true
  try {
    const task = await createFileListTask(selectedDevice.value, path)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function readFile(path = filePath.value) {
  if (!selectedDevice.value || !path.trim()) return
  filePath.value = path
  submitting.value = true
  try {
    const task = await createFileReadTask(selectedDevice.value, path)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function hashFile(path = filePath.value) {
  if (!selectedDevice.value || !path.trim()) return
  filePath.value = path
  submitting.value = true
  try {
    const task = await createFileHashTask(selectedDevice.value, path)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function searchFiles() {
  if (!selectedDevice.value || !filePath.value.trim() || !searchQuery.value.trim()) return
  submitting.value = true
  try {
    const task = await createFileSearchTask(selectedDevice.value, filePath.value,
      searchQuery.value, searchMode.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function queryGitStatus() {
  if (!selectedDevice.value || !gitRepository.value.trim()) return
  submitting.value = true
  try {
    const task = await createGitStatusTask(selectedDevice.value, gitRepository.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function queryGitDiff() {
  if (!selectedDevice.value || !gitRepository.value.trim()) return
  submitting.value = true
  try {
    const paths = gitPaths.value.split(/\r?\n/).map((path) => path.trim()).filter(Boolean)
    const task = await createGitDiffTask(selectedDevice.value, gitRepository.value,
      gitStaged.value, paths)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function queryGitLog() {
  if (!selectedDevice.value || !gitRepository.value.trim()) return
  submitting.value = true
  try {
    const task = await createGitLogTask(selectedDevice.value, gitRepository.value, gitRef.value, 20)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function createGitBranch() {
  if (!selectedDevice.value || !gitRepository.value.trim() || !gitBranchName.value.trim()
      || !currentGitHead.value || !selectedWorkspaceLockId.value) return
  submitting.value = true
  try {
    const task = await createGitBranchTask(selectedDevice.value, gitRepository.value,
      gitBranchName.value, currentGitHead.value, selectedWorkspaceLockId.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function createGitCommit() {
  const paths = gitCommitPaths.value.split(/\r?\n/).map((path) => path.trim()).filter(Boolean)
  if (!selectedDevice.value || !gitRepository.value.trim() || !gitCommitMessage.value.trim()
      || !paths.length || !currentGitHead.value || !selectedWorkspaceLockId.value) return
  submitting.value = true
  try {
    const task = await createGitCommitTask(selectedDevice.value, gitRepository.value,
      gitCommitMessage.value, paths, currentGitHead.value, selectedWorkspaceLockId.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function writeFile() {
  if (!selectedDevice.value || !filePath.value.trim()) return
  submitting.value = true
  try {
    const expected = fileOverwrite.value && fileHashResult.value.path === filePath.value
      ? String(fileHashResult.value.sha256 ?? '') : ''
    const task = await createFileWriteTask(selectedDevice.value, filePath.value,
      fileEditContent.value, fileOverwrite.value, expected, selectedWorkspaceLockId.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function applyPatch() {
  if (!selectedDevice.value || !filePath.value.trim()
      || !filePatch.value.trim() || !currentFileSha.value) return
  submitting.value = true
  try {
    const task = await createFileApplyPatchTask(selectedDevice.value, filePath.value,
      filePatch.value, currentFileSha.value, selectedWorkspaceLockId.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function createDirectory() {
  if (!selectedDevice.value || !fileDestination.value.trim()) return
  submitting.value = true
  try {
    const task = await createFileMkdirTask(selectedDevice.value, fileDestination.value,
      selectedWorkspaceLockId.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function copyFile() {
  if (!selectedDevice.value || !filePath.value.trim() || !fileDestination.value.trim()) return
  submitting.value = true
  try {
    const task = await createFileCopyTask(selectedDevice.value, filePath.value,
      fileDestination.value, selectedWorkspaceLockId.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function moveFile() {
  if (!selectedDevice.value || !filePath.value.trim() || !fileDestination.value.trim()) return
  submitting.value = true
  try {
    const task = await createFileMoveTask(selectedDevice.value, filePath.value,
      fileDestination.value, selectedWorkspaceLockId.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function deleteEntry() {
  if (!selectedDevice.value || !filePath.value.trim()) return
  submitting.value = true
  try {
    const task = await createFileDeleteTask(selectedDevice.value, filePath.value,
      recursiveDelete.value, selectedWorkspaceLockId.value)
    await refresh(); await loadEvents(task.taskId)
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

function loadIntoEditor() {
  if (typeof fileReadResult.value.content === 'string'
      && fileReadResult.value.encoding === 'TEXT') {
    filePath.value = String(fileReadResult.value.path ?? filePath.value)
    fileEditContent.value = fileReadResult.value.content
    fileOverwrite.value = true
  }
}

function selectWorkspace(workspace: AgentWorkspace) {
  filePath.value = workspace.path
  gitRepository.value = workspace.path
  if (!buildWorkingDirectory.value) buildWorkingDirectory.value = workspace.path
  if (!artifactRootDirectory.value) artifactRootDirectory.value = workspace.path
  void listFiles(workspace.path)
}

function openEntry(entry: AgentFileEntry) {
  if (entry.type === 'DIRECTORY') void listFiles(entry.path)
  else void readFile(entry.path)
}

function formatBytes(value: number) {
  if (!Number.isFinite(value) || value <= 0) return '0 B'
  const units = ['B', 'KB', 'MB', 'GB', 'TB']
  const unit = Math.min(Math.floor(Math.log(value) / Math.log(1024)), units.length - 1)
  return `${(value / (1024 ** unit)).toFixed(unit ? 1 : 0)} ${units[unit]}`
}

async function requestAuthority() {
  if (!selectedDevice.value) return
  submitting.value = true
  try {
    await createAuthoritySession(selectedDevice.value, authorityPreset.value)
    await refresh()
  } catch (cause) { error.value = toApiError(cause).message }
  finally { submitting.value = false }
}

async function revokeAuthority(session: AuthoritySession) {
  try { await revokeAuthoritySession(session.sessionId); await refresh() }
  catch (cause) { error.value = toApiError(cause).message }
}

function authorityTerminal(status: AuthoritySession['status']) {
  return ['DENIED', 'FAILED', 'EXPIRED', 'REVOKED'].includes(status)
}

async function approve(task: AgentTask) {
  try { await approveAgentTask(task.taskId); await refresh() }
  catch (cause) { error.value = toApiError(cause).message }
}

async function cancel(task: AgentTask) {
  try { await cancelAgentTask(task.taskId); await refresh() }
  catch (cause) { error.value = toApiError(cause).message }
}

async function retry(task: AgentTask) {
  try { const next = await retryAgentTask(task.taskId); await refresh(); await loadEvents(next.taskId) }
  catch (cause) { error.value = toApiError(cause).message }
}

function terminal(state: AgentTaskState) {
  return ['SUCCEEDED', 'FAILED', 'CANCELLED', 'TIMED_OUT', 'REJECTED'].includes(state)
}

function isExecutionCapability(capability?: string) {
  return capability === 'terminal.execute' || capability === 'process.start'
    || capability === 'build.execute'
}

function stateClass(state: AgentTaskState) {
  if (state === 'SUCCEEDED') return 'chip-ok'
  if (['FAILED', 'TIMED_OUT', 'REJECTED'].includes(state)) return 'chip-alert'
  if (state === 'RUNNING' || state === 'ACCEPTED') return 'chip-relay'
  return 'chip-idle'
}

function stateLabel(state: AgentTaskState) {
  return ({
    CREATED: '已创建', DISPATCHED: '已投递', RECEIVED: '设备已接收',
    WAITING_APPROVAL: '等待审批', ACCEPTED: '已接受', RUNNING: '执行中',
    SUCCEEDED: '成功', FAILED: '失败', CANCELLED: '已取消',
    TIMED_OUT: '已超时', REJECTED: '已拒绝',
  } as Record<AgentTaskState, string>)[state]
}

function desktopStateClass(state: string) {
  if (state === 'ONLINE') return 'chip-ok'
  if (state === 'DEGRADED' || state === 'RECONNECTING' || state === 'STARTING') return 'chip-relay'
  return 'chip-alert'
}

function deviceName(id: string) { return devices.byId(id)?.deviceName ?? id }
function pretty(value: unknown) { return JSON.stringify(value ?? {}, null, 2) }

onMounted(() => {
  devices.startPolling()
  timer = window.setInterval(() => {
    if (document.visibilityState === 'visible' && !loading.value && !submitting.value) void refresh()
  }, 3000)
})
onUnmounted(() => {
  devices.stopPolling()
  if (timer !== null) clearInterval(timer)
})
</script>

<template>
  <header class="topbar">
    <RouterLink class="btn" :to="{ name: 'devices' }">← 返回设备</RouterLink>
    <div class="spacer" />
    <button class="btn" :disabled="loading || devices.loading" @click="device ? refresh() : devices.refresh()">刷新</button>
  </header>

  <div class="page">
    <div class="page-head">
      <div>
        <h1 class="h1">{{ device ? `${device.deviceName} · Agent` : '设备 Agent' }}</h1>
        <p v-if="device" class="sub">{{ device.os }} · {{ device.online ? '在线' : '离线' }} · 仅显示此设备的 Agent 数据</p>
      </div>
    </div>

    <NoticeBanner :message="error" tone="error" @dismiss="error = ''" />

    <div v-if="!device" class="card card-pad">
      <p class="sub" role="status">
        {{ !devices.loadedOnce ? '正在读取设备…' : devices.error || '未找到此设备，或该设备不属于当前账号。' }}
      </p>
    </div>
    <template v-else>
    <div class="readouts" style="margin-bottom: 18px">
      <div class="readout" :class="{ 'is-live': activeCount > 0 }">
        <div class="readout-val">{{ activeCount }}</div><div class="readout-lab eyebrow">进行中</div>
      </div>
      <div class="readout">
        <div class="readout-val">{{ waitingCount }}</div><div class="readout-lab eyebrow">等待审批</div>
      </div>
      <div class="readout">
        <div class="readout-val">{{ succeededCount }}</div><div class="readout-lab eyebrow">已成功</div>
      </div>
    </div>

    <section class="card agent-status-card">
      <div class="card-head">
        <h3 class="h3">Agent 运行状态</h3><div class="spacer" />
        <span class="mono sub">{{ device.deviceName }}</span>
      </div>
      <div v-if="agentProfile" class="agent-status-grid card-pad">
        <div><span class="eyebrow">Agent Service</span><strong>{{ agentProfile.agentVersion }}</strong></div>
        <div><span class="eyebrow">Desktop Agent</span><span class="chip" :class="desktopStateClass(agentProfile.desktopSessionState)">{{ agentProfile.desktopSessionState }}</span></div>
        <div><span class="eyebrow">桌面会话 / PID</span><strong class="mono">{{ desktopAgent.sessionId ?? '—' }} / {{ desktopAgent.pid ?? '—' }}</strong></div>
        <div><span class="eyebrow">实际执行器</span><strong>{{ desktopAgent.osExecutor ?? agentProfile.profile.authorityOsExecutor ?? '—' }}</strong></div>
        <div><span class="eyebrow">工具接口协商</span><strong>{{ agentCapabilities.filter((item) => item.available).length }} 项可用</strong></div>
        <div><span class="eyebrow">最后上报</span><strong>{{ formatWhen(agentProfile.updatedAt) }}</strong></div>
      </div>
      <div v-else class="empty compact"><div class="empty-title">所选设备尚未上报 Agent 画像</div></div>
    </section>

    <DevicePerceptionPanel :device-id="selectedDevice" />
    <section class="card agent-compose">
      <div class="card-head"><h3 class="h3">最小闭环验证</h3><div class="spacer" /><span class="mono sub">task.echo / device.get_profile</span></div>
      <div class="card-pad compose-row">
        <label class="field compose-message"><input v-model="echoMessage" maxlength="4096" placeholder="回显内容" /></label>
        <button class="btn btn-primary" :disabled="submitting || !selectedDevice || !echoMessage.trim()" @click="submitEcho">发送回显</button>
        <button class="btn" :disabled="submitting || !selectedDevice" @click="requestProfile">采集画像</button>
      </div>
    </section>

    <section class="card terminal-compose">
      <div class="card-head">
        <h3 class="h3">命令与程序执行</h3><div class="spacer" />
        <span class="chip" :class="fullAccessHarness ? 'chip-ok' : 'chip-alert'">
          {{ fullAccessHarness ? 'Full Access 已激活' : '需要 Full Access' }}
        </span>
        <span class="mono sub">terminal.execute / process.start · 需批准</span>
      </div>
      <div class="card-pad terminal-compose-grid">
        <label class="select-field">
          <span class="label">执行方式</span>
          <select v-model="executionKind" class="select-control">
            <option value="SHELL">Shell 命令</option><option value="PROGRAM">结构化程序</option>
          </select>
        </label>
        <label v-if="executionKind === 'SHELL'" class="select-field">
          <span class="label">Shell</span>
          <select v-model="terminalShell" class="select-control">
            <option value="AUTO">自动选择</option><option value="POWERSHELL">PowerShell</option>
            <option value="CMD">CMD</option><option value="BASH">Bash</option><option value="SH">sh</option>
          </select>
        </label>
        <label class="field terminal-workdir">
          <span class="eyebrow">工作目录（留空使用 Agent 默认目录）</span>
          <input v-model="terminalWorkingDirectory" maxlength="1024" placeholder="C:\\workspace 或 /home/user/project" />
        </label>
        <label class="field terminal-timeout">
          <span class="eyebrow">超时（秒）</span>
          <input v-model.number="terminalTimeoutSeconds" type="number" min="1" max="600" />
        </label>
        <label v-if="executionKind === 'SHELL'" class="field terminal-command">
          <span class="eyebrow">命令</span>
          <textarea v-model="terminalCommand" maxlength="32768" rows="5" spellcheck="false" placeholder="输入要在目标设备执行的命令" />
        </label>
        <template v-else>
          <label class="field terminal-command">
            <span class="eyebrow">程序路径或可执行文件名</span>
            <input v-model="processProgram" maxlength="1024" placeholder="例如 git、python、C:\\Tools\\app.exe 或 /usr/bin/git" />
          </label>
          <label class="field terminal-command">
            <span class="eyebrow">参数（每行一个，原样传给程序，不经过 Shell）</span>
            <textarea v-model="processArguments" rows="5" spellcheck="false" placeholder="--version&#10;--verbose" />
          </label>
          <label class="check terminal-command"><input v-model="processWaitForExit" type="checkbox" /> 等待程序退出并采集输出；关闭后仅启动并返回 PID</label>
        </template>
        <div class="terminal-submit">
          <span class="sub">任意 Shell 和通用程序启动仅在目标设备实际上报 Full Access Harness 后开放；它仍使用当前用户身份，不会获得 Administrator/SYSTEM。参数数组不会经过 Shell 拼接，任务仍需批准。</span>
          <button class="btn btn-primary" :disabled="submitting || !selectedDevice || !executionReady || !fullAccessHarness" @click="submitExecution">创建执行任务</button>
        </div>
      </div>
    </section>

    <section class="card process-card">
      <div class="card-head">
        <h3 class="h3">设备进程</h3><div class="spacer" />
        <span class="mono sub">process.list / process.terminate</span>
      </div>
      <div class="card-pad process-toolbar">
        <label class="field process-filter"><input v-model="processFilter" maxlength="256" placeholder="按进程名筛选（可留空）" @keyup.enter="queryProcesses" /></label>
        <button class="btn btn-primary" :disabled="submitting || !selectedDevice" @click="queryProcesses">查询进程</button>
        <span class="sub">{{ processes.length ? `最近结果 ${processes.length} 项` : '尚未查询' }}</span>
      </div>
      <div v-if="!processes.length" class="empty compact"><div class="empty-title">查询后在这里管理目标设备进程</div></div>
      <div v-else class="process-table-wrap">
        <table class="process-table">
          <thead><tr><th>PID</th><th>名称</th><th>父 PID</th><th>路径</th><th>操作</th></tr></thead>
          <tbody>
            <tr v-for="process in processes" :key="process.pid">
              <td class="mono">{{ process.pid }}</td><td><strong>{{ process.name }}</strong><span v-if="process.current" class="chip chip-idle">Agent</span></td>
              <td class="mono">{{ process.parentPid }}</td><td class="mono process-path">{{ process.executable || '—' }}</td>
              <td class="process-actions">
                <button class="btn btn-sm" :disabled="submitting || process.current" @click="terminateProcess(process, false)">请求关闭</button>
                <button class="btn btn-danger btn-sm" :disabled="submitting || process.current" @click="terminateProcess(process, true)">强制结束</button>
              </td>
            </tr>
          </tbody>
        </table>
      </div>
    </section>

    <section class="card service-card">
      <div class="card-head">
        <h3 class="h3">系统服务</h3><div class="spacer" />
        <span class="mono sub">Windows SCM / Linux systemd</span>
      </div>
      <div class="card-pad service-toolbar">
        <label class="field service-filter"><input v-model="serviceQuery" maxlength="256" placeholder="按服务名或说明筛选（可留空）" @keyup.enter="queryServices" /></label>
        <select v-model="serviceState" class="select-control service-state" aria-label="服务状态">
          <option value="ALL">全部状态</option><option value="RUNNING">运行中</option>
          <option value="STOPPED">已停止</option><option value="FAILED">失败</option>
          <option value="START_PENDING">正在启动</option><option value="STOP_PENDING">正在停止</option>
          <option value="PAUSED">已暂停</option>
        </select>
        <select v-model="serviceScope" class="select-control service-scope" aria-label="服务范围">
          <option value="SYSTEM">系统服务</option><option value="USER">用户服务（systemd）</option>
        </select>
        <button class="btn btn-primary" :disabled="submitting || !selectedDevice" @click="queryServices">查询服务</button>
        <span class="sub">{{ services.length ? `最近结果 ${services.length} 项` : '尚未查询' }}</span>
      </div>
      <p class="service-warning">启动、停止和重启均需逐次批准，并受目标设备当前 OS 权限约束；MyFolder Agent 自身服务不可在这里停止。</p>
      <div v-if="!services.length" class="empty compact"><div class="empty-title">查询后在这里管理 Windows Service 或 systemd unit</div></div>
      <div v-else class="service-table-wrap">
        <table class="service-table">
          <thead><tr><th>服务</th><th>状态</th><th>PID</th><th>范围</th><th>操作</th></tr></thead>
          <tbody>
            <tr v-for="service in services" :key="`${service.scope}:${service.name}`">
              <td><strong>{{ service.displayName || service.name }}</strong><small class="mono">{{ service.name }}</small></td>
              <td><span class="chip" :class="serviceStateClass(service.state)">{{ service.state }}</span><small v-if="service.subState">{{ service.subState }}</small></td>
              <td class="mono">{{ service.processId || '—' }}</td>
              <td><span class="chip chip-idle">{{ service.platform }} · {{ service.scope }}</span><span v-if="service.protected" class="chip chip-alert">受保护</span></td>
              <td class="service-actions">
                <button class="btn btn-sm" :disabled="submitting || service.protected || service.state === 'RUNNING' || service.state === 'START_PENDING'" @click="controlService(service, 'START')">启动</button>
                <button class="btn btn-sm" :disabled="submitting || service.protected || service.state === 'STOPPED' || service.state === 'STOP_PENDING'" @click="controlService(service, 'STOP')">停止</button>
                <button class="btn btn-danger btn-sm" :disabled="submitting || service.protected" @click="controlService(service, 'RESTART')">重启</button>
              </td>
            </tr>
          </tbody>
        </table>
      </div>
    </section>

    <section class="card desktop-observation-card">
      <div class="card-head"><h3 class="h3">Windows 桌面与窗口</h3><div class="spacer" />
        <span class="mono sub">Desktop Agent · 物理像素</span>
      </div>
      <div class="card-pad desktop-observation-toolbar">
        <input v-model="windowQuery" class="field" maxlength="256" placeholder="按窗口标题或类名筛选" aria-label="窗口筛选" />
        <button class="btn" :disabled="submitting || !desktopCapabilityAvailable('desktop.list_displays')"
          @click="submitDesktopObservation('displays')">读取显示器</button>
        <button class="btn btn-primary" :disabled="submitting || !desktopCapabilityAvailable('desktop.list_windows')"
          @click="submitDesktopObservation('windows')">读取窗口列表</button>
      </div>
      <p class="card-pad desktop-observation-note">
        当前仅支持 Windows 交互桌面；窗口引用 60 秒内有效，重新读取后旧引用失效。
        激活、窗口状态、鼠标动作、输入文本和按键须在下方任务列表审批；鼠标坐标以目标窗口客户区左上角为原点，且目标必须已在前台。
        文本会作为任务参数保存在服务端，请勿输入密码、令牌等敏感信息。输入成功只证明系统接受事件，不代表应用已完成预期动作。
        过期、标题变化或系统未完成操作时需重新读取。
        控件树仅在审批后读取有限的 UI Automation 名称、类型与边界；名称可能包含隐私内容，请谨慎授权。
        精确查找同样需要审批，只返回匹配项，不会点击或修改控件。
        不支持锁屏、安全桌面及尚未接入的 SYSTEM/高权限桌面桥接。
      </p>
      <div v-if="desktopDisplays.length" class="card-pad desktop-display-list">
        <span v-for="display in desktopDisplays" :key="display.displayId" class="desktop-display-item">
          <span class="chip chip-idle">{{ display.primary ? '主屏' : '显示器' }} {{ display.displayId }} ·
            {{ display.bounds.width }}×{{ display.bounds.height }} ·
            ({{ display.bounds.x }}, {{ display.bounds.y }}) · {{ display.rotationDegrees ?? '—' }}°</span>
          <button class="btn" :disabled="submitting || !desktopCapabilityAvailable('desktop.capture_display')"
            @click="submitDesktopObservation('capture', undefined, undefined, display.displayId)">截图</button>
        </span>
      </div>
      <div v-if="displayCaptureUrl" class="card-pad desktop-capture-preview">
        <p class="sub">{{ displayCapture?.displayId }} · {{ displayCapture?.width }}×{{ displayCapture?.height }} ·
          {{ formatWhen(String(displayCapture?.capturedAt ?? '')) }} · SHA-256 {{ displayCapture?.sha256 }}</p>
        <img :src="displayCaptureUrl" alt="指定显示器的单帧截图" />
      </div>
      <div v-if="windowSnapshot" class="card-pad sub">
        快照 {{ formatWhen(String(windowSnapshot.result?.observedAt ?? '')) }} · {{ desktopWindows.length }} 个窗口
        <span v-if="windowSnapshot.result?.truncated">（结果已截断，请缩小筛选范围）</span>
      </div>
      <div v-if="desktopWindows.length" class="card-pad desktop-observation-toolbar">
        <span class="sub">精确查找控件</span>
        <input v-model="controlName" class="field" maxlength="128" placeholder="名称（可留空）" aria-label="精确控件名称" />
        <input v-model="controlAutomationId" class="field" maxlength="128" placeholder="Automation ID（可留空）" aria-label="精确 Automation ID" />
      </div>
      <div v-if="desktopWindows.length" class="card-pad desktop-observation-toolbar">
        <span class="sub">鼠标客户区坐标</span>
        <input v-model.number="clickClientX" class="field" type="number" min="0" max="16383" step="1" placeholder="X" aria-label="点击客户区 X 坐标" />
        <input v-model.number="clickClientY" class="field" type="number" min="0" max="16383" step="1" placeholder="Y" aria-label="点击客户区 Y 坐标" />
        <select v-model="desktopMouseKind" class="select-control" aria-label="鼠标动作">
          <option value="MOVE">移动</option><option value="DOUBLE_CLICK">双击</option><option value="SCROLL">滚轮</option>
        </select>
        <input v-if="desktopMouseKind === 'SCROLL'" v-model.number="desktopWheelSteps" class="field" type="number" min="-3" max="3" step="1" placeholder="正数上滚，负数下滚" aria-label="滚轮步数，正数上滚，负数下滚" />
      </div>
      <div v-if="desktopWindows.length" class="card-pad desktop-observation-toolbar">
        <span class="sub">普通文本（会记录在任务中）</span>
        <input v-model="desktopPlainText" class="field" type="text" maxlength="256" autocomplete="off" placeholder="仅非敏感文本，先在目标窗口内设置焦点" aria-label="输入到目标窗口的普通文本" />
      </div>
      <div v-if="desktopWindows.length" class="card-pad desktop-observation-toolbar">
        <span class="sub">单次按键（无组合键）</span>
        <select v-model="desktopKey" class="select-control" aria-label="发送到目标窗口的按键">
          <option v-for="key in ['ENTER', 'TAB', 'ESCAPE', 'BACKSPACE', 'DELETE', 'UP', 'DOWN', 'LEFT', 'RIGHT', 'HOME', 'END', 'PAGE_UP', 'PAGE_DOWN']" :key="key" :value="key">{{ key }}</option>
        </select>
      </div>
      <div v-if="desktopWindows.length" class="desktop-window-table-wrap">
        <table class="desktop-window-table">
          <thead><tr><th>窗口 / 类名</th><th>PID</th><th>位置与尺寸</th><th>状态</th><th>操作</th></tr></thead>
          <tbody><tr v-for="window in desktopWindows" :key="window.windowId">
            <td><strong>{{ window.title || '（无标题）' }}</strong><small class="mono">{{ window.className }}</small></td>
            <td class="mono">{{ window.processId }}</td>
            <td class="mono">{{ window.bounds.x }}, {{ window.bounds.y }} · {{ window.bounds.width }}×{{ window.bounds.height }}
              <small>客户区 {{ window.clientBounds?.x ?? '—' }}, {{ window.clientBounds?.y ?? '—' }} · {{ window.clientBounds?.width ?? '—' }}×{{ window.clientBounds?.height ?? '—' }}</small>
              <small>{{ window.dpi }} DPI · {{ window.displayId }}</small></td>
            <td>{{ window.foreground ? '前台' : window.minimized ? '最小化' : window.maximized ? '最大化' : '后台' }}</td>
            <td><div class="desktop-window-actions">
              <button class="btn" :disabled="submitting || !desktopCapabilityAvailable('ui.snapshot_tree')"
                @click="submitDesktopObservation('tree', window.windowId)">读取控件树</button>
              <button class="btn" :disabled="submitting || (!controlName.trim() && !controlAutomationId.trim()) || !desktopCapabilityAvailable('ui.find_controls')"
                @click="submitDesktopObservation('find', window.windowId)">查找控件</button>
              <button class="btn" :disabled="submitting || !window.canActivate || !desktopCapabilityAvailable('desktop.activate_window')"
                @click="submitDesktopObservation('activate', window.windowId)">激活</button>
              <button class="btn" :disabled="submitting || !window.canActivate || window.minimized || !desktopCapabilityAvailable('desktop.set_window_state')"
                @click="submitDesktopObservation('state', window.windowId, 'MINIMIZE')">最小化</button>
              <button class="btn" :disabled="submitting || !window.canActivate || window.maximized || !desktopCapabilityAvailable('desktop.set_window_state')"
                @click="submitDesktopObservation('state', window.windowId, 'MAXIMIZE')">最大化</button>
              <button class="btn" :disabled="submitting || !window.canActivate || (!window.minimized && !window.maximized) || !desktopCapabilityAvailable('desktop.set_window_state')"
                @click="submitDesktopObservation('state', window.windowId, 'RESTORE')">还原</button>
              <button class="btn" :disabled="submitting || !window.foreground || !window.canActivate || !desktopCapabilityAvailable('desktop.click_window')"
                @click="submitDesktopObservation('click', window.windowId)">单击</button>
              <button class="btn" :disabled="submitting || !window.foreground || !window.canActivate || !desktopCapabilityAvailable('desktop.mouse_action')"
                @click="submitDesktopObservation('mouse', window.windowId)">鼠标动作</button>
              <button class="btn" :disabled="submitting || !window.foreground || !window.canActivate || !desktopPlainText || !desktopCapabilityAvailable('desktop.type_text')"
                @click="submitDesktopObservation('type', window.windowId)">输入文本</button>
              <button class="btn" :disabled="submitting || !window.foreground || !window.canActivate || !desktopCapabilityAvailable('desktop.press_key')"
                @click="submitDesktopObservation('key', window.windowId)">按键</button>
            </div></td>
          </tr></tbody>
        </table>
      </div>
      <p v-else class="card-pad sub">{{ windowSnapshot ? '本次筛选未发现窗口。' : '选择已提供桌面能力的设备后读取；不自动采集窗口标题。' }}</p>
      <div v-if="uiTreeSnapshot" class="card-pad">
        <p class="sub">控件树 · {{ String(uiTreeSnapshot.result?.windowId ?? '') }} · {{ uiTreeNodes.length }} 个节点
          <span v-if="uiTreeSnapshot.result?.truncated">（已达到深度或节点上限）</span></p>
        <div class="desktop-window-table-wrap"><table class="desktop-window-table">
          <thead><tr><th>层级</th><th>名称</th><th>Automation ID</th><th>控件类型</th><th>状态</th></tr></thead>
          <tbody><tr v-for="node in uiTreeNodes" :key="String(node.index)">
            <td class="mono">{{ node.depth }} / {{ node.parentIndex }}</td><td>{{ node.name || '—' }}</td>
            <td class="mono">{{ node.automationId || '—' }}</td><td class="mono">{{ node.controlType }}</td>
            <td>{{ node.enabled ? '可用' : '不可用' }} · {{ node.offscreen ? '屏幕外' : '可见' }}</td>
          </tr></tbody>
        </table></div>
      </div>
      <div v-if="uiFindSnapshot" class="card-pad">
        <p class="sub">精确查找 · {{ String(uiFindSnapshot.result?.windowId ?? '') }} · {{ uiFindMatches.length }} 个匹配 / 已检查 {{ uiFindSnapshot.result?.visitedNodes ?? 0 }} 个节点
          <span v-if="uiFindSnapshot.result?.truncated">（达到搜索上限，结果可能不完整）</span></p>
        <div v-if="uiFindMatches.length" class="desktop-window-table-wrap"><table class="desktop-window-table">
          <thead><tr><th>层级</th><th>名称</th><th>Automation ID</th><th>控件类型</th><th>状态</th></tr></thead>
          <tbody><tr v-for="match in uiFindMatches" :key="String(match.index)">
            <td class="mono">{{ match.depth }} / {{ match.parentIndex }}</td><td>{{ match.name || '—' }}</td>
            <td class="mono">{{ match.automationId || '—' }}</td><td class="mono">{{ match.controlType }}</td>
            <td>{{ match.enabled ? '可用' : '不可用' }} · {{ match.offscreen ? '屏幕外' : '可见' }}</td>
          </tr></tbody>
        </table></div>
        <p v-else class="sub">本次有界搜索未找到精确匹配；可能不在扫描范围内。</p>
      </div>
    </section>

    <section class="card desktop-open-card">
      <div class="card-head">
        <h3 class="h3">交互式桌面打开</h3><div class="spacer" />
        <span class="mono sub">desktop.open · Desktop Agent</span>
      </div>
      <div class="card-pad desktop-open-grid">
        <label class="select-field desktop-open-type">
          <span class="label">目标类型</span>
          <select v-model="desktopTargetType" class="select-control">
            <option value="FILE">文件</option><option value="DIRECTORY">目录</option>
            <option value="URL">URL</option>
          </select>
        </label>
        <label class="field desktop-open-target">
          <span class="eyebrow">目标</span>
          <input v-model="desktopTarget" maxlength="2048"
            :placeholder="desktopTargetType === 'URL' ? 'https://example.com' : '目标设备上的绝对路径'"
            @keyup.enter="submitDesktopOpen" />
        </label>
        <button class="btn btn-primary desktop-open-submit"
          :disabled="submitting || !selectedDevice || !desktopTarget.trim() || (!!desktopApplication.trim() && !fullAccessHarness)"
          @click="submitDesktopOpen">创建打开任务</button>
        <label class="field desktop-open-application">
          <span class="eyebrow">指定应用（仅 Full Access Harness）</span>
          <input v-model="desktopApplication" maxlength="1024" :disabled="!fullAccessHarness"
            placeholder="留空则使用系统默认应用；例如 code 或 C:\Tools\editor.exe" />
        </label>
        <label class="field desktop-open-workdir">
          <span class="eyebrow">应用工作目录</span>
          <input v-model="desktopWorkingDirectory" maxlength="2048"
            :disabled="!fullAccessHarness || !desktopApplication.trim()" placeholder="可留空" />
        </label>
        <label class="field desktop-open-arguments">
          <span class="eyebrow">应用参数（每行一个；目标会作为最后一个参数）</span>
          <textarea v-model="desktopArguments" rows="3" spellcheck="false"
            :disabled="!fullAccessHarness || !desktopApplication.trim()" placeholder="--new-window" />
        </label>
        <p class="desktop-open-policy">
          Standard：仅能用系统默认应用打开已授权工作区内的文件/目录和 HTTP(S) URL。
          Full Access：可访问当前用户能访问的路径，并可通过参数数组启动任意应用。窗口始终由用户会话 Desktop Agent 打开，不在后台 Service 的 Session 0 中启动。
        </p>
      </div>
    </section>

    <section class="card build-card">
      <div class="card-head">
        <h3 class="h3">构建与环境快照</h3><div class="spacer" />
        <span class="mono sub">build.environment.snapshot / build.execute</span>
      </div>
      <div class="card-pad build-compose-grid">
        <label class="field build-workdir">
          <span class="eyebrow">目标设备上的授权工作区</span>
          <input v-model="buildWorkingDirectory" maxlength="1024"
            placeholder="C:\\workspace\\project 或 /home/user/project" />
        </label>
        <button class="btn" :disabled="submitting || !selectedDevice"
          @click="snapshotBuildEnvironment">采集环境</button>
        <label class="select-field build-system">
          <span class="label">构建系统</span>
          <select v-model="buildSystem" class="select-control">
            <option value="CMAKE">CMake</option><option value="NINJA">Ninja</option>
            <option value="MAKE">Make</option><option value="MSBUILD">MSBuild</option>
            <option value="DOTNET">dotnet</option><option value="MAVEN">Maven</option>
            <option value="GRADLE">Gradle</option><option value="NPM">npm</option>
            <option value="CARGO">Cargo</option><option value="GO">Go</option>
            <option value="QMAKE">qmake</option><option value="CUSTOM">自定义程序（Full Access）</option>
          </select>
        </label>
        <label v-if="buildSystem === 'CUSTOM'" class="field build-program">
          <span class="eyebrow">自定义构建程序</span>
          <input v-model="buildProgram" maxlength="1024" :disabled="!fullAccessHarness"
            placeholder="绝对路径或可执行文件名" />
        </label>
        <label class="field build-timeout">
          <span class="eyebrow">超时（秒）</span>
          <input v-model.number="buildTimeoutSeconds" type="number" min="1" max="3600" />
        </label>
        <label class="field build-arguments">
          <span class="eyebrow">参数（每行一个，不经过 Shell）</span>
          <textarea v-model="buildArguments" rows="4" spellcheck="false"
            placeholder="--build&#10;build&#10;--config&#10;Release" />
        </label>
        <div class="build-submit">
          <span class="sub">预置工具从目标设备 PATH 解析。构建会执行项目代码，因此需要批准并限制在授权工作区；Standard 禁止覆盖 PATH 与动态加载器变量。</span>
          <button class="btn btn-primary"
            :disabled="submitting || !selectedDevice || !buildWorkingDirectory.trim() || (buildSystem === 'CUSTOM' && (!fullAccessHarness || !buildProgram.trim()))"
            @click="submitBuild">创建构建任务</button>
        </div>
      </div>
      <div v-if="buildTools.length" class="build-environment-summary">
        <div class="build-host">
          <span class="eyebrow">最近环境快照</span>
          <strong>{{ buildEnvironment.osName ?? '—' }} · {{ buildEnvironment.cpuArchitecture ?? '—' }}</strong>
          <small class="mono">{{ buildEnvironment.workingDirectory || '未指定工作目录' }}</small>
        </div>
        <div class="build-tool-grid">
          <div v-for="tool in buildTools" :key="tool.name" class="build-tool">
            <span class="chip" :class="tool.available ? (tool.directExecutionSupported ? 'chip-ok' : 'chip-relay') : 'chip-idle'">{{ tool.name }}</span>
            <strong>{{ tool.available ? (tool.version?.split('\n')[0] || '已发现') : '未安装' }}</strong>
            <small class="mono">{{ tool.executable || '—' }}</small>
          </div>
        </div>
      </div>
      <div v-else class="empty compact"><div class="empty-title">采集后显示构建工具路径、版本与系统环境；敏感环境变量不会返回</div></div>
    </section>

    <section class="card artifact-card">
      <div class="card-head">
        <h3 class="h3">制品清单与签名</h3><div class="spacer" />
        <span class="mono sub">artifact.manifest · SHA-256 / Authenticode</span>
      </div>
      <div class="card-pad artifact-compose-grid">
        <label class="field artifact-root">
          <span class="eyebrow">制品根目录（授权工作区内）</span>
          <input v-model="artifactRootDirectory" maxlength="2048"
            placeholder="C:\\workspace\\project 或 /home/user/project" />
        </label>
        <label class="field artifact-limit">
          <span class="eyebrow">总大小上限（GiB）</span>
          <input v-model.number="artifactMaximumGiB" type="number" min="1" max="1024" />
        </label>
        <label class="select-field artifact-target">
          <span class="label">接收设备</span>
          <select v-model="artifactTargetDeviceId" class="select-control">
            <option value="">选择同账号客户端</option>
            <option v-for="device in artifactTargetDevices" :key="device.deviceId" :value="device.deviceId">
              {{ device.deviceName }} · {{ device.online ? '在线' : '离线（将使用 Relay）' }}
            </option>
          </select>
        </label>
        <label class="field artifact-destination">
          <span class="eyebrow">目标设备保存目录（相对接收根目录）</span>
          <input v-model="artifactDestinationPath" maxlength="1024" placeholder="inbox/artifacts" />
        </label>
        <label class="field artifact-paths">
          <span class="eyebrow">制品相对路径（每行一个，最多 256 个）</span>
          <textarea v-model="artifactPaths" rows="5" spellcheck="false"
            placeholder="dist/MyFolder-2.0.0-Windows-x64.exe&#10;dist/myfolder-client_2.0.0_amd64.deb" />
        </label>
        <div class="artifact-policy">
          <label class="check"><input v-model="artifactIncludeSignature" type="checkbox" /> 检查平台签名</label>
          <label class="check"><input v-model="artifactRequireValidSignature" type="checkbox"
            :disabled="!artifactIncludeSignature" /> 要求所有制品签名有效，否则任务失败</label>
          <span class="sub">路径必须相对于制品根目录且不能包含 <code>..</code>；发送最多 64 个文件，并按 LAN → P2P → Relay 自动回退。</span>
          <button class="btn btn-primary"
            :disabled="submitting || !selectedDevice || !artifactRootDirectory.trim() || !artifactPaths.trim() || (artifactRequireValidSignature && !artifactIncludeSignature)"
            @click="createArtifactManifest">生成制品清单</button>
          <button class="btn"
            :disabled="submitting || !selectedDevice || !artifactRootDirectory.trim() || !artifactPathList.length || artifactPathList.length > 64 || !artifactTargetDeviceId || !artifactDestinationPath.trim() || (artifactRequireValidSignature && !artifactIncludeSignature)"
            @click="sendArtifacts">校验并发送到设备</button>
        </div>
      </div>
      <div v-if="artifacts.length" class="artifact-result">
        <div class="artifact-manifest-head">
          <span><span class="eyebrow">清单 SHA-256</span><code>{{ artifactManifest.manifestSha256 }}</code></span>
          <strong>{{ artifactManifest.artifactCount }} 个制品 · {{ formatBytes(Number(artifactManifest.totalBytes ?? 0)) }}</strong>
        </div>
        <div class="artifact-table-wrap">
          <table class="artifact-table">
            <thead><tr><th>制品</th><th>大小</th><th>SHA-256</th><th>签名</th></tr></thead>
            <tbody>
              <tr v-for="artifact in artifacts" :key="artifact.relativePath">
                <td><strong>{{ artifact.name }}</strong><small class="mono">{{ artifact.relativePath }}</small></td>
                <td class="mono">{{ formatBytes(artifact.size) }}</td>
                <td><code>{{ artifact.sha256 }}</code></td>
                <td><span class="chip" :class="artifactSignatureClass(artifact.signature.status)">{{ artifact.signature.status }}</span><small>{{ artifact.signature.verifier }}</small></td>
              </tr>
            </tbody>
          </table>
        </div>
      </div>
      <div v-else class="empty compact"><div class="empty-title">生成后显示每个制品的大小、SHA-256 和平台签名状态</div></div>
    </section>

    <section class="card application-card">
      <div class="card-head">
        <h3 class="h3">应用安装、修复与卸载</h3><div class="spacer" />
        <span class="chip chip-alert">CRITICAL · 每次批准</span>
        <span class="mono sub">app.install / app.repair / app.uninstall</span>
      </div>
      <div class="card-pad application-compose-grid">
        <label class="select-field application-operation">
          <span class="label">操作</span>
          <select v-model="applicationOperation" class="select-control">
            <option value="INSTALL">安装本地包</option>
            <option value="REPAIR">用本地包修复</option>
            <option value="UNINSTALL">卸载明确应用</option>
          </select>
        </label>
        <label class="field application-wait">
          <span class="eyebrow">运行过久告警（分钟）</span>
          <input v-model.number="applicationWaitMinutes" type="number" min="1" max="60" />
        </label>
        <template v-if="applicationOperation !== 'UNINSTALL'">
          <label class="field application-package-path">
            <span class="eyebrow">目标设备上的本地安装包</span>
            <input v-model="applicationPackagePath" maxlength="2048"
              placeholder="Windows: C:\packages\app.msi；Linux: /opt/packages/app.deb" />
          </label>
          <label class="field application-sha">
            <span class="eyebrow">预期 SHA-256（必填）</span>
            <input v-model="applicationExpectedSha256" maxlength="64" class="mono"
              placeholder="64 位十六进制摘要" />
          </label>
          <label class="check application-signature">
            <input v-model="applicationRequireValidSignature" type="checkbox" />
            要求平台签名有效（Linux 当前会在无法验证时安全拒绝）
          </label>
        </template>
        <label v-else class="field application-package-id">
          <span class="eyebrow">明确包标识</span>
          <input v-model="applicationPackageId" maxlength="128"
            placeholder="Windows MSI ProductCode：{GUID}；Linux：Debian 包名" />
        </label>
        <div class="application-submit">
          <span class="sub">仅执行结构化系统安装器，不接受任意命令、参数或在线仓库地址。安装/修复包必须位于授权工作区，且摘要必须与创建任务时固定的 SHA-256 一致。系统安装事务开始后不提供强制取消。</span>
          <button class="btn btn-danger"
            :disabled="submitting || !selectedDevice || (applicationOperation === 'UNINSTALL' ? !applicationPackageId.trim() : (!applicationPackagePath.trim() || !/^[0-9a-f]{64}$/i.test(applicationExpectedSha256.trim())))"
            @click="submitApplicationOperation">创建高风险任务</button>
        </div>
      </div>
    </section>

    <section class="card file-tools-card">
      <div class="card-head">
        <h3 class="h3">远程工作区与文件</h3><div class="spacer" />
        <span class="mono sub">workspace.* / file.*</span>
      </div>
      <div class="card-pad workspace-authorize-grid">
        <label class="field workspace-path">
          <span class="eyebrow">目标设备上的工作区目录</span>
          <input v-model="workspacePath" maxlength="2048" placeholder="C:\\workspace 或 /home/user/project" @keyup.enter="authorizeWorkspace" />
        </label>
        <label class="field workspace-label">
          <span class="eyebrow">显示名称</span><input v-model="workspaceLabel" maxlength="128" placeholder="可留空" />
        </label>
        <button class="btn btn-primary" :disabled="submitting || !selectedDevice || !workspacePath.trim()" @click="authorizeWorkspace">申请授权</button>
        <button class="btn" :disabled="submitting || !selectedDevice" @click="listWorkspaces">刷新工作区</button>
        <p class="sub workspace-help">Standard 模式只允许访问这里授权的真实目录；授权任务必须由用户批准，符号链接不能借此越界。</p>
      </div>
      <div class="workspace-chips">
        <div v-for="workspace in workspaces" :key="workspace.path" class="workspace-chip-wrap">
          <button class="workspace-chip" @click="selectWorkspace(workspace)">
            <strong>{{ workspace.label }}</strong><span class="mono">{{ workspace.path }}</span>
          </button>
          <button class="workspace-lock-action" :disabled="submitting" title="创建独占锁获取任务" @click="acquireWorkspaceLock(workspace)">锁定</button>
          <button class="workspace-revoke" :disabled="submitting" title="创建撤销任务" @click="revokeWorkspace(workspace)">撤销</button>
        </div>
        <span v-if="!workspaces.length" class="sub">尚未查询到授权工作区</span>
      </div>

      <div class="workspace-lock-panel">
        <div class="workspace-lock-controls">
          <label class="field lock-ttl">
            <span class="eyebrow">独占锁租期（秒）</span>
            <input v-model.number="workspaceLockTtlSeconds" type="number" min="30" max="3600" />
          </label>
          <label class="select-field lock-select">
            <span class="label">文件变更使用的锁</span>
            <select v-model="selectedWorkspaceLockId" class="select-control">
              <option value="">不携带锁（仅适用于未锁定工作区）</option>
              <option v-for="lock in workspaceLocks" :key="lock.lockId" :value="lock.lockId">
                {{ lock.paths.join(' + ') }} · 至 {{ formatWhen(lock.expiresAt) }}
              </option>
            </select>
          </label>
          <button class="btn" :disabled="submitting || !selectedDevice" @click="listWorkspaceLocks">刷新锁</button>
        </div>
        <div v-if="workspaceLocks.length" class="workspace-lock-list">
          <div v-for="lock in workspaceLocks" :key="lock.lockId" class="workspace-lock-row">
            <span class="task-main"><strong>独占 {{ lock.paths.length }} 个工作区</strong><small class="mono">{{ lock.lockId }} · {{ lock.paths.join(' · ') }}</small></span>
            <span class="chip chip-relay">至 {{ formatWhen(lock.expiresAt) }}</span>
            <button class="btn btn-sm" :disabled="submitting" @click="releaseWorkspaceLock(lock)">释放</button>
          </div>
        </div>
        <p v-else class="sub">锁只存在于本次客户端进程；到期、释放或客户端退出后自动失效。</p>
      </div>

      <div class="card-pad file-toolbar">
        <label class="field file-path"><input v-model="filePath" maxlength="2048" placeholder="授权工作区内的目录或文件路径" @keyup.enter="listFiles()" /></label>
        <button class="btn" :disabled="submitting || !selectedDevice || !filePath.trim()" @click="listFiles()">列出目录</button>
        <button class="btn" :disabled="submitting || !selectedDevice || !filePath.trim()" @click="readFile()">读取文件</button>
        <button class="btn" :disabled="submitting || !selectedDevice || !filePath.trim()" @click="hashFile()">计算 SHA-256</button>
      </div>
      <div class="file-browser-grid">
        <div class="file-list-panel">
          <div class="file-panel-head"><strong>目录内容</strong><span class="mono sub">{{ fileListPath || '—' }}</span></div>
          <div v-if="!fileEntries.length" class="empty compact"><div class="empty-title">选择工作区或输入目录路径</div></div>
          <button v-for="entry in fileEntries" :key="entry.path" class="file-entry" @click="openEntry(entry)">
            <span class="file-kind">{{ entry.type === 'DIRECTORY' ? 'DIR' : entry.type === 'FILE' ? 'FILE' : 'OTHER' }}</span>
            <span class="task-main"><strong>{{ entry.name }}</strong><small class="mono">{{ entry.path }}</small></span>
            <span class="mono sub">{{ entry.type === 'FILE' ? formatBytes(entry.size) : '' }}</span>
          </button>
        </div>
        <div class="file-preview-panel">
          <div class="file-panel-head"><strong>读取 / 哈希结果</strong></div>
          <div v-if="fileHashResult.sha256" class="hash-result">
            <span class="eyebrow">SHA-256 · {{ formatBytes(Number(fileHashResult.size ?? 0)) }}</span>
            <code>{{ fileHashResult.sha256 }}</code>
          </div>
          <div v-if="fileReadResult.content !== undefined" class="file-preview">
            <div class="terminal-meta mono">
              <span>{{ fileReadResult.encoding }}</span><span>{{ formatBytes(Number(fileReadResult.totalBytes ?? 0)) }}</span>
              <span v-if="fileReadResult.truncated">仅显示前 {{ formatBytes(Number(fileReadResult.bytesRead ?? 0)) }}</span>
              <button v-if="fileReadResult.encoding === 'TEXT'" class="btn btn-sm" @click="loadIntoEditor">载入编辑器</button>
            </div>
            <pre>{{ fileReadResult.content }}</pre>
          </div>
          <div v-if="fileReadResult.content === undefined && !fileHashResult.sha256" class="empty compact"><div class="empty-title">点击文件可读取，或计算文件哈希</div></div>
        </div>
      </div>

      <div class="file-mutation-grid">
        <div class="mutation-editor">
          <div class="file-panel-head"><strong>原子写入</strong><span class="sub">新建文件，或使用当前 SHA-256 安全覆盖</span></div>
          <textarea v-model="fileEditContent" maxlength="4194304" rows="8" spellcheck="false" placeholder="UTF-8 文本内容；目标使用上方当前路径" />
          <div class="mutation-actions">
            <label class="check"><input v-model="fileOverwrite" type="checkbox" /> 覆盖现有文件</label>
            <span v-if="fileOverwrite" class="mono sub">precondition: {{ fileHashResult.path === filePath ? (fileHashResult.sha256 ?? '请先计算当前文件 SHA-256') : '请先计算当前文件 SHA-256' }}</span>
            <button class="btn btn-primary" :disabled="submitting || !selectedDevice || !filePath.trim()" @click="writeFile">创建写入任务</button>
          </div>
        </div>
        <div class="mutation-operations">
          <div class="file-panel-head"><strong>路径变更</strong><span class="sub">所有操作都需要设备端批准</span></div>
          <label class="field"><span class="eyebrow">目标路径</span><input v-model="fileDestination" maxlength="2048" placeholder="新目录、复制目标或移动目标的完整路径" /></label>
          <div class="mutation-buttons">
            <button class="btn" :disabled="submitting || !fileDestination.trim()" @click="createDirectory">创建目录</button>
            <button class="btn" :disabled="submitting || !filePath.trim() || !fileDestination.trim()" @click="copyFile">复制当前文件</button>
            <button class="btn" :disabled="submitting || !filePath.trim() || !fileDestination.trim()" @click="moveFile">移动/重命名</button>
          </div>
          <div class="danger-zone">
            <label class="check"><input v-model="recursiveDelete" type="checkbox" /> 递归删除目录</label>
            <button class="btn btn-danger" :disabled="submitting || !filePath.trim()" @click="deleteEntry">创建删除任务</button>
            <span class="sub">删除至少为 ASK_EVERY_TIME，且不能删除授权工作区根目录。</span>
          </div>
        </div>
      </div>

      <div class="patch-panel">
        <div class="file-panel-head">
          <strong>Unified diff 补丁</strong>
          <span class="sub">显式作用于上方当前文件；上下文或 SHA-256 不匹配时不会写入</span>
        </div>
        <textarea v-model="filePatch" maxlength="2000000" rows="9" spellcheck="false" placeholder="@@ -1,2 +1,2 @@&#10; context&#10;-old line&#10;+new line" />
        <div class="patch-actions">
          <span class="mono sub">expected SHA-256: {{ currentFileSha || '请先对当前文件计算 SHA-256' }}</span>
          <button class="btn btn-primary" :disabled="submitting || !selectedDevice || !filePath.trim() || !filePatch.trim() || !currentFileSha" @click="applyPatch">创建补丁任务</button>
        </div>
      </div>

      <div class="card-pad search-toolbar">
        <label class="field search-query"><input v-model="searchQuery" maxlength="256" placeholder="搜索文件名或文本内容" @keyup.enter="searchFiles" /></label>
        <select v-model="searchMode" class="select-control search-mode" aria-label="搜索范围"><option value="BOTH">名称 + 内容</option><option value="NAME">仅名称</option><option value="CONTENT">仅内容</option></select>
        <button class="btn btn-primary" :disabled="submitting || !selectedDevice || !filePath.trim() || !searchQuery.trim()" @click="searchFiles">在当前路径搜索</button>
      </div>
      <div v-if="searchResults.length" class="search-results">
        <button v-for="result in searchResults" :key="`${result.path}:${result.line}:${result.matchKinds.join(',')}`" class="search-result" @click="result.type === 'DIRECTORY' ? listFiles(result.path) : readFile(result.path)">
          <span class="task-main"><strong>{{ result.name }} <small>{{ result.matchKinds.join(' + ') }}</small></strong><small class="mono">{{ result.path }}<template v-if="result.line">:{{ result.line }}</template></small><span v-if="result.preview" class="search-preview">{{ result.preview }}</span></span>
        </button>
      </div>

      <div class="git-panel">
        <div class="file-panel-head">
          <strong>Git 只读检查</strong>
          <span class="sub">status / diff / log · 参数直接传给 Git，不经过 Shell</span>
        </div>
        <div class="git-controls">
          <label class="field git-repository">
            <span class="eyebrow">授权工作区中的仓库或子目录</span>
            <input v-model="gitRepository" maxlength="2048" placeholder="选择上方工作区会自动填入" />
          </label>
          <label class="field git-ref">
            <span class="eyebrow">日志 ref（可留空）</span>
            <input v-model="gitRef" maxlength="256" placeholder="main / HEAD~10" />
          </label>
          <label class="check"><input v-model="gitStaged" type="checkbox" /> 查看 staged diff</label>
          <button class="btn" :disabled="submitting || !gitRepository.trim()" @click="queryGitStatus">状态</button>
          <button class="btn" :disabled="submitting || !gitRepository.trim()" @click="queryGitDiff">Diff</button>
          <button class="btn" :disabled="submitting || !gitRepository.trim()" @click="queryGitLog">提交记录</button>
        </div>
        <label class="field git-paths">
          <span class="eyebrow">Diff pathspec（可留空，每行一个相对路径）</span>
          <textarea v-model="gitPaths" rows="3" maxlength="131072" spellcheck="false" placeholder="src/main.cpp&#10;tests/" />
        </label>
        <div class="git-results">
          <div class="git-status-result">
            <div class="file-panel-head"><strong>Status · {{ gitStatusResult.branch || '—' }}</strong><span class="sub">{{ gitStatusResult.clean === true ? '工作区干净' : `${gitStatusResult.count ?? 0} 项变化` }}</span></div>
            <div v-if="!gitStatusEntries.length" class="empty compact"><div class="empty-title">尚无状态结果或工作区干净</div></div>
            <div v-for="entry in gitStatusEntries" :key="`${entry.path}:${entry.originalPath ?? ''}`" class="git-status-row">
              <code>{{ entry.index }}{{ entry.workTree }}</code>
              <span class="task-main"><strong>{{ entry.path }}</strong><small v-if="entry.originalPath">来自 {{ entry.originalPath }}</small></span>
            </div>
          </div>
          <div class="git-diff-result">
            <div class="file-panel-head"><strong>{{ gitDiffResult.staged ? 'Staged diff' : 'Working-tree diff' }}</strong><span v-if="gitDiffResult.truncated" class="chip chip-relay">已截断</span></div>
            <pre>{{ gitDiffResult.diff || '尚未查询 diff，或当前没有差异。' }}</pre>
          </div>
        </div>
        <div v-if="gitCommits.length" class="git-log-list">
          <div v-for="commit in gitCommits" :key="commit.hash" class="git-commit-row">
            <code>{{ commit.hash.slice(0, 10) }}</code>
            <span class="task-main"><strong>{{ commit.subject }}</strong><small>{{ commit.authorName }} &lt;{{ commit.authorEmail }}&gt; · {{ formatWhen(commit.authoredAt) }}</small></span>
          </div>
        </div>
        <div class="git-mutation-panel">
          <div class="file-panel-head">
            <strong>受控 Git 变更</strong>
            <span class="mono sub">
              HEAD {{ currentGitHead ? currentGitHead.slice(0, 12) : '请先查询日志' }}
              · {{ selectedWorkspaceLockId ? '已选择工作区锁' : '需要工作区锁' }}
            </span>
          </div>
          <div class="git-mutation-grid">
            <div class="git-mutation-form">
              <span class="eyebrow">创建分支（不切换工作树）</span>
              <label class="field"><input v-model="gitBranchName" maxlength="128" placeholder="feature/agent-work" /></label>
              <button class="btn btn-secondary" :disabled="submitting || !gitRepository.trim() || !gitBranchName.trim() || !currentGitHead || !selectedWorkspaceLockId" @click="createGitBranch">
                从当前 HEAD 创建分支
              </button>
            </div>
            <div class="git-mutation-form git-commit-form">
              <span class="eyebrow">仅提交明确列出的文件</span>
              <label class="field"><input v-model="gitCommitMessage" maxlength="10000" placeholder="提交说明" /></label>
              <label class="field"><textarea v-model="gitCommitPaths" rows="3" placeholder="每行一个仓库相对路径&#10;src/main.cpp&#10;docs/README.md"></textarea></label>
              <button class="btn btn-primary" :disabled="submitting || !gitRepository.trim() || !gitCommitMessage.trim() || !gitCommitPaths.trim() || !currentGitHead || !selectedWorkspaceLockId" @click="createGitCommit">
                审批并提交所列文件
              </button>
            </div>
          </div>
          <p class="git-mutation-note">分支与提交均校验预期 HEAD；提交不会运行 Git hooks、不会签名，也不会自动包含未列出的文件。</p>
        </div>
      </div>
    </section>

    <section class="card authority-card">
      <div class="card-head">
        <h3 class="h3">Authority Session</h3><div class="spacer" />
        <span class="mono sub">Harness × OS Executor</span>
      </div>
      <div class="card-pad compose-row">
        <select v-model="authorityPreset" class="select-control compose-device" aria-label="权限预设">
          <option value="STANDARD">Standard · 受限 / User</option>
          <option value="FULL_ACCESS">Full Access · 放开 Harness / User</option>
          <option value="FULL_TRUST">Full Trust · 放开 Harness / Administrator</option>
          <option value="SYSTEM_MODE">SYSTEM Mode · 放开 Harness / LocalSystem</option>
        </select>
        <button class="btn btn-primary" :disabled="submitting || !selectedDevice" @click="requestAuthority">申请此设备的权限</button>
        <span class="sub authority-note">会话默认 1 小时；Full Trust/SYSTEM 必须由设备证明真实提权状态。</span>
      </div>
      <div v-if="!authoritySessions.length" class="empty compact"><div class="empty-title">还没有权限会话</div></div>
      <div v-for="session in authoritySessions" :key="session.sessionId" class="authority-row">
        <span class="task-main">
          <strong>{{ session.preset }} · {{ deviceName(session.deviceId) }}</strong>
          <small>{{ session.harnessPolicy }} / {{ session.osExecutor }} · {{ formatWhen(session.createdAt) }}</small>
        </span>
        <span class="chip" :class="session.status === 'ACTIVE' ? 'chip-ok' : authorityTerminal(session.status) ? 'chip-alert' : 'chip-idle'">{{ session.status }}</span>
        <button v-if="!authorityTerminal(session.status)" class="btn btn-danger btn-sm" @click="revokeAuthority(session)">撤销</button>
      </div>
    </section>

    <div class="agent-grid">
      <section class="card">
        <div class="card-head"><h3 class="h3">任务</h3><div class="spacer" /><span class="mono sub">{{ tasks.length }}</span></div>
        <div v-if="!tasks.length" class="empty"><div class="empty-title">此设备还没有 Agent 任务</div></div>
        <button v-for="task in tasks" :key="task.taskId" class="task-row" :class="{ active: selectedTaskId === task.taskId }" @click="loadEvents(task.taskId)">
          <span class="task-main"><strong>{{ task.capability }}</strong><small>{{ deviceName(task.deviceId) }} · {{ formatWhen(task.updatedAt) }}</small></span>
          <span class="chip" :class="stateClass(task.state)">{{ stateLabel(task.state) }}</span>
        </button>
      </section>

      <section class="card">
        <div class="card-head"><h3 class="h3">事件时间线</h3><div class="spacer" /><span v-if="selectedTask" class="mono sub">{{ selectedTask.traceId }}</span></div>
        <div v-if="!selectedTask" class="empty"><div class="empty-title">选择一个任务</div><div class="empty-sub sub">查看设备接收、执行和结果事件。</div></div>
        <template v-else>
          <div class="task-actions card-pad">
            <button v-if="selectedTask.state === 'WAITING_APPROVAL'" class="btn btn-primary btn-sm" @click="approve(selectedTask)">批准</button>
            <button v-if="!terminal(selectedTask.state)" class="btn btn-danger btn-sm" @click="cancel(selectedTask)">取消</button>
            <button v-else-if="selectedTask.state !== 'SUCCEEDED'" class="btn btn-sm" @click="retry(selectedTask)">重试</button>
            <span class="mono sub">attempt {{ selectedTask.attemptNo }} · deadline {{ formatWhen(selectedTask.deadline) }}</span>
            <span v-if="selectedTask.leaseOwner" class="mono sub">lease {{ selectedTask.leaseOwner.slice(0, 8) }}… · 至 {{ formatWhen(selectedTask.leaseExpiresAt || '') }}</span>
          </div>
          <div v-for="event in events" :key="event.eventId" class="event-row">
            <span class="event-seq mono">#{{ event.sequence }}</span>
            <span class="event-line"><strong>{{ event.eventType }}</strong><small>{{ event.message || `${event.actorType}:${event.actorId}` }} · {{ formatWhen(event.createdAt) }}</small></span>
            <span class="chip" :class="stateClass(event.state)">{{ stateLabel(event.state) }}</span>
          </div>
          <div v-if="selectedTask.result || selectedTask.errorCode" class="result card-pad">
            <div class="eyebrow">Result</div>
            <div v-if="isExecutionCapability(selectedTask.capability)" class="terminal-result">
              <p v-if="selectedTask.errorCode" class="terminal-error">{{ selectedTask.errorCode }} · {{ selectedTask.errorMessage }}</p>
              <div class="terminal-meta mono">
                <span>exit {{ selectedTerminalResult.exitCode ?? '—' }}</span>
                <span>pid {{ selectedTerminalResult.pid ?? '—' }}</span>
                <span>{{ selectedTerminalResult.durationMs ?? '—' }} ms</span>
                <span v-if="selectedTerminalResult.truncated">输出已截断</span>
              </div>
              <pre>{{ terminalOutput || '（命令没有产生输出）' }}</pre>
            </div>
            <pre v-else-if="selectedTask.result">{{ pretty(selectedTask.result) }}</pre>
            <p v-else class="sub" style="color: var(--alert)">{{ selectedTask.errorCode }} · {{ selectedTask.errorMessage }}</p>
          </div>
          <div v-else-if="isExecutionCapability(selectedTask.capability) && terminalOutput" class="result card-pad">
            <div class="eyebrow">Live output</div><pre class="terminal-live">{{ terminalOutput }}</pre>
          </div>
        </template>
      </section>
    </div>
    </template>
  </div>
</template>

<style scoped>
.compose-row { display: flex; gap: 8px; flex-wrap: wrap; }
.agent-status-card { margin-bottom: 14px; }
.agent-status-grid { display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: 14px; }
.agent-status-grid > div { display: flex; min-width: 0; flex-direction: column; gap: 6px; }
.agent-status-grid strong { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; font-size: 12px; }
.compose-device { width: min(300px, 100%); min-width: 0; }
.compose-message { flex: 1; min-width: 240px; }
.authority-card { margin-top: 14px; }
.terminal-compose { margin-top: 14px; }
.terminal-compose-grid { display: grid; grid-template-columns: repeat(12, minmax(0, 1fr)); gap: 10px; }
.terminal-compose-grid { align-items: end; }
.terminal-compose-grid .field { display: grid; gap: 5px; min-width: 0; height: auto; min-height: 36px; padding: 8px 11px; }
.terminal-compose-grid > .select-field { grid-column: span 2; }
.terminal-compose-grid > .field { grid-column: span 2; }
.terminal-compose-grid > .terminal-workdir { grid-column: span 6; }
.terminal-compose-grid > .terminal-timeout { grid-column: span 2; }
.terminal-compose-grid .eyebrow { display: block; }
.terminal-compose-grid .field input { width: 100%; }
.terminal-command { grid-column: 1 / -1; }
.terminal-command textarea { width: 100%; resize: vertical; border: 0; outline: 0; background: transparent; color: var(--ink); font: 12px/1.6 var(--data); }
.terminal-submit { grid-column: 1 / -1; display: flex; align-items: center; justify-content: space-between; gap: 12px; }
.process-card { margin-top: 14px; }
.process-toolbar { display: flex; align-items: center; gap: 8px; }
.process-filter { flex: 1; min-width: 220px; }
.process-table-wrap { max-height: 460px; overflow: auto; border-top: 1px solid var(--line-soft); }
.process-table { width: 100%; border-collapse: collapse; font-size: 11px; }
.process-table th { position: sticky; top: 0; z-index: 1; background: var(--sunken); color: var(--muted); text-align: left; font-weight: 500; }
.process-table th, .process-table td { padding: 9px 12px; border-bottom: 1px solid var(--line-soft); vertical-align: middle; }
.process-table td:nth-child(1), .process-table td:nth-child(3) { width: 90px; }
.process-table td:nth-child(2) { min-width: 160px; }
.process-table td strong { margin-right: 7px; }
.process-path { max-width: 320px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: var(--muted); }
.process-actions { display: flex; gap: 6px; white-space: nowrap; }
.service-card { margin-top: 14px; }
.service-toolbar { display: flex; align-items: center; gap: 8px; }
.service-filter { flex: 1; min-width: 240px; }
.service-state { min-width: 130px; }
.service-scope { min-width: 170px; }
.service-warning { margin: 0; padding: 0 14px 11px; color: var(--muted); font-size: 10.5px; }
.service-table-wrap { max-height: 520px; overflow: auto; border-top: 1px solid var(--line-soft); }
.service-table { width: 100%; border-collapse: collapse; font-size: 11px; }
.service-table th { position: sticky; top: 0; z-index: 1; background: var(--sunken); color: var(--muted); text-align: left; font-weight: 500; }
.service-table th, .service-table td { padding: 9px 12px; border-bottom: 1px solid var(--line-soft); vertical-align: middle; }
.service-table td:first-child { min-width: 260px; }
.service-table td:first-child strong, .service-table td:first-child small { display: block; }
.service-table td:first-child small, .service-table td:nth-child(2) small { margin-top: 3px; color: var(--muted); }
.service-table td:nth-child(3) { width: 90px; }
.service-table td:nth-child(4) { min-width: 170px; }
.service-table td:nth-child(4) .chip + .chip { margin-left: 5px; }
.service-actions { display: flex; gap: 6px; white-space: nowrap; }
.desktop-observation-card { margin-top: 14px; }
.desktop-observation-toolbar { display: flex; gap: 10px; flex-wrap: wrap; align-items: center; }
.desktop-observation-toolbar input { flex: 1; min-width: 180px; }
.desktop-observation-note { margin: 0; color: var(--muted); font-size: 11px; line-height: 1.6; }
.desktop-display-list { display: flex; flex-wrap: wrap; gap: 8px; }
.desktop-window-table-wrap { overflow-x: auto; }
.desktop-window-table { width: 100%; border-collapse: collapse; font-size: 12px; }
.desktop-window-table th, .desktop-window-table td { padding: 12px; text-align: left; border-top: 1px solid var(--line-soft); }
.desktop-window-table td:first-child { min-width: 180px; max-width: 360px; overflow-wrap: anywhere; }
.desktop-window-table small { display: block; color: var(--muted); margin-top: 4px; }
.desktop-window-actions { display: flex; flex-wrap: wrap; gap: 6px; min-width: 200px; }
.desktop-display-item { display: inline-flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.desktop-capture-preview img { display: block; max-width: 100%; max-height: 540px; border: 1px solid var(--line-soft); border-radius: 8px; }
.desktop-capture-preview .sub { overflow-wrap: anywhere; }
.desktop-open-card { margin-top: 14px; }
.desktop-open-grid { display: grid; grid-template-columns: 150px minmax(320px, 1fr) auto; align-items: end; gap: 9px; }
.desktop-open-grid .field { padding: 9px 11px; }
.desktop-open-grid .eyebrow { display: block; margin-bottom: 6px; }
.desktop-open-application { grid-column: 1 / 3; }
.desktop-open-workdir { grid-column: 3; }
.desktop-open-arguments { grid-column: 1 / -1; }
.desktop-open-arguments textarea { width: 100%; resize: vertical; border: 0; outline: 0; background: transparent; color: var(--ink); font: 11px/1.45 var(--data); }
.desktop-open-policy { grid-column: 1 / -1; margin: 0; color: var(--muted); font-size: 10.5px; line-height: 1.55; }
.build-card { margin-top: 14px; }
.build-compose-grid { display: grid; grid-template-columns: minmax(300px, 1fr) 150px 150px auto; align-items: end; gap: 9px; }
.build-compose-grid .field { padding: 9px 11px; }
.build-compose-grid .eyebrow { display: block; margin-bottom: 6px; }
.build-workdir { grid-column: 1 / 4; }
.build-system { grid-column: 1 / 3; }
.build-program { grid-column: 3 / 5; }
.build-timeout { grid-column: 3 / 5; }
.build-arguments { grid-column: 1 / -1; }
.build-arguments textarea { width: 100%; resize: vertical; border: 0; outline: 0; background: transparent; color: var(--ink); font: 11px/1.45 var(--data); }
.build-submit { grid-column: 1 / -1; display: flex; align-items: center; justify-content: space-between; gap: 14px; }
.build-submit .sub { max-width: 780px; line-height: 1.55; }
.build-environment-summary { border-top: 1px solid var(--line-soft); }
.build-host { display: flex; align-items: center; gap: 12px; padding: 11px 14px; border-bottom: 1px solid var(--line-soft); }
.build-host small { margin-left: auto; max-width: 45%; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: var(--muted); }
.build-tool-grid { display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); max-height: 360px; overflow: auto; }
.build-tool { min-width: 0; display: grid; grid-template-columns: 78px minmax(0, 1fr); gap: 5px 9px; padding: 10px 12px; border-right: 1px solid var(--line-soft); border-bottom: 1px solid var(--line-soft); }
.build-tool strong { min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; font-size: 10.5px; }
.build-tool small { grid-column: 1 / -1; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: var(--muted); }
.artifact-card { margin-top: 14px; }
.artifact-compose-grid { display: grid; grid-template-columns: minmax(360px, 1fr) 170px; align-items: end; gap: 9px; }
.artifact-compose-grid .field { padding: 9px 11px; }
.artifact-compose-grid .eyebrow { display: block; margin-bottom: 6px; }
.artifact-paths, .artifact-policy { grid-column: 1 / -1; }
.artifact-paths textarea { width: 100%; resize: vertical; border: 0; outline: 0; background: transparent; color: var(--ink); font: 11px/1.45 var(--data); }
.artifact-policy { display: flex; align-items: center; flex-wrap: wrap; gap: 12px; }
.artifact-policy .sub { flex: 1; min-width: 280px; }
.artifact-policy code { color: var(--ink); font-family: var(--data); }
.artifact-result { border-top: 1px solid var(--line-soft); }
.artifact-manifest-head { display: flex; align-items: center; justify-content: space-between; gap: 16px; padding: 11px 14px; border-bottom: 1px solid var(--line-soft); }
.artifact-manifest-head > span { min-width: 0; }
.artifact-manifest-head .eyebrow { display: block; margin-bottom: 4px; }
.artifact-manifest-head code { display: block; overflow: hidden; text-overflow: ellipsis; color: var(--ink-2); font: 10.5px var(--data); }
.artifact-table-wrap { max-height: 430px; overflow: auto; }
.artifact-table { width: 100%; border-collapse: collapse; font-size: 11px; }
.artifact-table th { position: sticky; top: 0; z-index: 1; background: var(--sunken); color: var(--muted); text-align: left; font-weight: 500; }
.artifact-table th, .artifact-table td { padding: 9px 12px; border-bottom: 1px solid var(--line-soft); vertical-align: middle; }
.artifact-table td:first-child { min-width: 240px; }
.artifact-table td:first-child strong, .artifact-table td:first-child small, .artifact-table td:last-child small { display: block; }
.artifact-table td:first-child small, .artifact-table td:last-child small { margin-top: 3px; color: var(--muted); }
.artifact-table td:nth-child(2) { width: 100px; white-space: nowrap; }
.artifact-table td:nth-child(3) code { display: block; max-width: 420px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: var(--ink-2); font: 10px var(--data); }
.artifact-table td:last-child { min-width: 170px; }
.application-card { margin-top: 14px; border-color: color-mix(in srgb, var(--alert) 28%, var(--line)); }
.application-compose-grid { display: grid; grid-template-columns: 180px minmax(360px, 1fr) 170px; align-items: end; gap: 9px; }
.application-compose-grid .field { padding: 9px 11px; }
.application-compose-grid .eyebrow { display: block; margin-bottom: 6px; }
.application-package-path, .application-package-id { grid-column: 1 / 3; }
.application-sha { grid-column: 1 / -1; }
.application-signature { grid-column: 1 / -1; }
.application-submit { grid-column: 1 / -1; display: flex; align-items: center; justify-content: space-between; gap: 14px; padding-top: 3px; }
.application-submit .sub { max-width: 800px; line-height: 1.55; }
.btn-danger { border-color: color-mix(in srgb, var(--alert) 46%, var(--line)); background: var(--alert); color: white; }
.btn-danger:hover { filter: brightness(.94); }
.file-tools-card { margin-top: 14px; }
.workspace-authorize-grid { display: grid; grid-template-columns: minmax(300px, 1fr) minmax(160px, .35fr) auto auto; align-items: end; gap: 8px; }
.workspace-authorize-grid .field { padding: 9px 11px; }
.workspace-authorize-grid .eyebrow { display: block; margin-bottom: 6px; }
.workspace-help { grid-column: 1 / -1; margin: 2px 0 0; }
.workspace-chips { display: flex; flex-wrap: wrap; gap: 8px; padding: 0 14px 12px; border-bottom: 1px solid var(--line-soft); }
.workspace-chip-wrap { display: flex; max-width: 430px; border: 1px solid var(--line); border-radius: 8px; overflow: hidden; background: var(--surface); }
.workspace-chip { display: flex; min-width: 0; flex: 1; flex-direction: column; align-items: flex-start; gap: 3px; padding: 8px 10px; border: 0; background: transparent; color: var(--ink); cursor: pointer; text-align: left; }
.workspace-chip:hover { border-color: var(--signal); background: var(--signal-wash); }
.workspace-chip strong { font-size: 11px; }
.workspace-chip span { max-width: 100%; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: var(--muted); font-size: 10px; }
.workspace-lock-action { border: 0; border-left: 1px solid var(--line-soft); padding: 0 10px; background: transparent; color: var(--signal); cursor: pointer; font-size: 10px; }
.workspace-lock-action:hover { background: var(--signal-wash); }
.workspace-revoke { border: 0; border-left: 1px solid var(--line-soft); padding: 0 10px; background: transparent; color: var(--alert); cursor: pointer; font-size: 10px; }
.workspace-revoke:hover { background: color-mix(in srgb, var(--alert) 8%, transparent); }
.workspace-lock-panel { display: grid; gap: 9px; padding: 12px 14px; border-bottom: 1px solid var(--line-soft); background: color-mix(in srgb, var(--surface) 76%, transparent); }
.workspace-lock-controls { display: grid; grid-template-columns: 150px minmax(280px, 1fr) auto; align-items: end; gap: 8px; }
.workspace-lock-controls .field { padding: 8px 10px; }
.workspace-lock-controls .eyebrow { display: block; margin-bottom: 5px; }
.workspace-lock-list { display: grid; gap: 6px; }
.workspace-lock-row { display: flex; align-items: center; gap: 10px; padding: 8px 10px; border: 1px solid var(--line-soft); border-radius: 7px; background: var(--surface); }
.workspace-lock-row .task-main { min-width: 0; }
.workspace-lock-row small { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.file-toolbar, .search-toolbar { display: flex; align-items: center; gap: 8px; }
.file-path, .search-query { flex: 1; min-width: 240px; }
.search-mode { width: 150px; }
.file-browser-grid { display: grid; grid-template-columns: minmax(340px, .85fr) minmax(380px, 1.15fr); min-height: 240px; border-top: 1px solid var(--line-soft); border-bottom: 1px solid var(--line-soft); }
.file-list-panel { border-right: 1px solid var(--line-soft); max-height: 420px; overflow: auto; }
.file-preview-panel { min-width: 0; max-height: 420px; overflow: auto; background: var(--sunken); }
.file-panel-head { position: sticky; top: 0; z-index: 1; display: flex; align-items: center; gap: 10px; padding: 10px 12px; border-bottom: 1px solid var(--line-soft); background: var(--surface); }
.file-panel-head .sub { margin-left: auto; max-width: 70%; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.file-entry { width: 100%; display: flex; align-items: center; gap: 10px; padding: 9px 12px; border: 0; border-bottom: 1px solid var(--line-soft); background: var(--surface); color: var(--ink); cursor: pointer; text-align: left; }
.file-entry:hover { background: var(--signal-wash); }
.file-kind { width: 38px; color: var(--signal); font: 9px var(--data); letter-spacing: .08em; }
.hash-result { padding: 12px; border-bottom: 1px solid var(--line-soft); }
.hash-result code { display: block; margin-top: 7px; overflow-wrap: anywhere; color: var(--ink-2); font: 11px/1.5 var(--data); }
.file-preview { padding: 12px; }
.file-preview pre { max-height: 310px; overflow: auto; margin: 10px 0 0; padding: 12px; border: 1px solid #25463b; border-radius: 8px; background: #0d1714; color: #d6f5e8; white-space: pre-wrap; overflow-wrap: anywhere; font: 11px/1.55 var(--data); }
.file-mutation-grid { display: grid; grid-template-columns: minmax(400px, 1.1fr) minmax(340px, .9fr); border-bottom: 1px solid var(--line-soft); }
.mutation-editor { min-width: 0; border-right: 1px solid var(--line-soft); }
.mutation-editor textarea { width: 100%; min-height: 150px; resize: vertical; padding: 12px; border: 0; border-bottom: 1px solid var(--line-soft); outline: 0; background: var(--sunken); color: var(--ink); font: 11px/1.55 var(--data); }
.mutation-actions { display: flex; align-items: center; flex-wrap: wrap; gap: 9px; padding: 10px 12px; }
.mutation-actions .btn { margin-left: auto; }
.mutation-operations { min-width: 0; }
.mutation-operations > .field { display: block; margin: 12px; padding: 9px 11px; }
.mutation-operations .eyebrow { display: block; margin-bottom: 6px; }
.mutation-buttons { display: flex; flex-wrap: wrap; gap: 7px; padding: 0 12px 12px; }
.danger-zone { display: flex; align-items: center; flex-wrap: wrap; gap: 8px; margin: 0 12px 12px; padding: 11px; border: 1px solid color-mix(in srgb, var(--alert) 28%, var(--line)); border-radius: 8px; background: color-mix(in srgb, var(--alert) 5%, var(--surface)); }
.danger-zone .sub { flex-basis: 100%; }
.patch-panel { border-bottom: 1px solid var(--line-soft); background: var(--sunken); }
.patch-panel textarea { width: 100%; min-height: 170px; resize: vertical; padding: 12px; border: 0; border-bottom: 1px solid var(--line-soft); outline: 0; background: #0d1714; color: #d6f5e8; font: 11px/1.55 var(--data); }
.patch-actions { display: flex; align-items: center; justify-content: space-between; gap: 10px; padding: 10px 12px; }
.patch-actions .sub { min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.search-results { max-height: 320px; overflow: auto; border-top: 1px solid var(--line-soft); }
.search-result { width: 100%; display: flex; padding: 10px 14px; border: 0; border-bottom: 1px solid var(--line-soft); background: var(--surface); color: var(--ink); cursor: pointer; text-align: left; }
.search-result:hover { background: var(--signal-wash); }
.search-result strong small { margin-left: 6px; color: var(--signal); font: 9px var(--data); }
.search-preview { margin-top: 4px; color: var(--ink-2); font-size: 11px; }
.git-panel { border-top: 1px solid var(--line-soft); background: var(--sunken); }
.git-controls { display: grid; grid-template-columns: minmax(320px, 1fr) minmax(180px, .35fr) auto auto auto auto; align-items: end; gap: 8px; padding: 12px; }
.git-controls .field { padding: 8px 10px; }
.git-controls .eyebrow, .git-paths .eyebrow { display: block; margin-bottom: 5px; }
.git-paths { display: block; margin: 0 12px 12px; padding: 9px 10px; }
.git-paths textarea { width: 100%; resize: vertical; border: 0; outline: 0; background: transparent; color: var(--ink); font: 11px/1.45 var(--data); }
.git-results { display: grid; grid-template-columns: minmax(320px, .8fr) minmax(420px, 1.2fr); border-top: 1px solid var(--line-soft); }
.git-status-result { min-width: 0; border-right: 1px solid var(--line-soft); background: var(--surface); }
.git-status-row, .git-commit-row { display: flex; align-items: center; gap: 10px; padding: 9px 12px; border-bottom: 1px solid var(--line-soft); }
.git-status-row > code, .git-commit-row > code { flex: 0 0 auto; color: var(--signal); font: 10px var(--data); }
.git-diff-result { min-width: 0; }
.git-diff-result pre { max-height: 420px; overflow: auto; margin: 0; padding: 12px; background: #0d1714; color: #d6f5e8; white-space: pre; font: 10.5px/1.5 var(--data); }
.git-log-list { max-height: 300px; overflow: auto; border-top: 1px solid var(--line-soft); background: var(--surface); }
.git-mutation-panel { border-top: 1px solid var(--line-soft); background: color-mix(in srgb, var(--signal) 3%, var(--surface)); }
.git-mutation-grid { display: grid; grid-template-columns: minmax(240px, .7fr) minmax(360px, 1.3fr); gap: 12px; padding: 0 12px 12px; }
.git-mutation-form { display: flex; flex-direction: column; gap: 8px; min-width: 0; padding: 12px; border: 1px solid var(--line-soft); border-radius: 8px; background: var(--surface); }
.git-mutation-form .field { padding: 8px 10px; }
.git-mutation-form textarea { width: 100%; resize: vertical; border: 0; outline: 0; background: transparent; color: var(--ink); font: 11px/1.45 var(--data); }
.git-mutation-form .btn { align-self: flex-start; }
.git-mutation-note { margin: -2px 12px 12px; color: var(--muted); font-size: 10.5px; }
.authority-note { align-self: center; }
.authority-row { display: flex; align-items: center; gap: 10px; padding: 11px 14px; border-top: 1px solid var(--line-soft); }
.empty.compact { min-height: 72px; }
.agent-grid { display: grid; grid-template-columns: minmax(340px, .8fr) minmax(420px, 1.2fr); gap: 14px; margin-top: 14px; align-items: start; }
.task-row { width: 100%; border: 0; border-top: 1px solid var(--line-soft); background: var(--surface); padding: 12px 14px; display: flex; align-items: center; gap: 12px; color: var(--ink); cursor: pointer; text-align: left; }
.task-row:hover, .task-row.active { background: var(--signal-wash); }
.task-main, .event-line { min-width: 0; flex: 1; display: flex; flex-direction: column; gap: 3px; }
.task-main strong, .event-line strong { font-size: 12px; }
.task-main small, .event-line small { color: var(--muted); font-size: 10.5px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.task-actions { display: flex; align-items: center; gap: 8px; border-bottom: 1px solid var(--line-soft); }
.task-actions .mono { margin-left: auto; }
.event-row { display: flex; align-items: center; gap: 10px; padding: 11px 14px; border-bottom: 1px solid var(--line-soft); }
.event-seq { width: 38px; color: var(--faint); }
.result { border-top: 1px solid var(--line); background: var(--sunken); }
.result pre { margin: 8px 0 0; white-space: pre-wrap; overflow-wrap: anywhere; font: 11px/1.55 var(--data); color: var(--ink-2); }
.terminal-result pre, .terminal-live { max-height: 420px; overflow: auto; padding: 14px; background: #0d1714; color: #d6f5e8; border: 1px solid #25463b; border-radius: 8px; }
.terminal-meta { display: flex; flex-wrap: wrap; gap: 14px; margin-top: 8px; color: var(--muted); }
.terminal-error { margin: 8px 0; color: var(--alert); font-size: 12px; }
@media (max-width: 980px) { .agent-grid { grid-template-columns: 1fr; } .agent-status-grid { grid-template-columns: repeat(2, minmax(0, 1fr)); } .terminal-compose-grid, .desktop-open-grid, .build-compose-grid, .artifact-compose-grid, .application-compose-grid { grid-template-columns: 1fr; } .terminal-compose-grid > .field, .terminal-command, .terminal-submit, .desktop-open-grid > *, .build-compose-grid > *, .artifact-compose-grid > *, .application-compose-grid > * { grid-column: 1; } .build-tool-grid { grid-template-columns: 1fr; } .build-submit, .build-host, .artifact-manifest-head, .application-submit { align-items: flex-start; flex-direction: column; } .build-host small { margin-left: 0; max-width: 100%; } .process-toolbar, .service-toolbar, .file-toolbar, .search-toolbar { flex-wrap: wrap; } .workspace-authorize-grid { grid-template-columns: 1fr 1fr; } .workspace-path, .workspace-help { grid-column: 1 / -1; } .workspace-lock-controls, .git-controls { grid-template-columns: 1fr; } .file-browser-grid, .file-mutation-grid, .git-results, .git-mutation-grid { grid-template-columns: 1fr; } .file-list-panel, .mutation-editor, .git-status-result { border-right: 0; border-bottom: 1px solid var(--line-soft); } }
@media (max-width: 980px) {
  .terminal-compose-grid > .select-field { grid-column: 1; }
}
</style>
