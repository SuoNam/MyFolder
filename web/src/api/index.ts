import axios, { type AxiosInstance } from 'axios'

// ---------------------------------------------------------------------------
// Server contract for MyFolder v2.0.0 (v1 routes remain during migration).
//
// Legacy v1 conventions were verified against the deployed service. New v2
// routes follow the local contracts and tests; this is not a deployment claim.
// Two conventions matter:
//
//  1. Auth is the raw JWT in `Authorization` — NO "Bearer " prefix.
//  2. Two response envelopes coexist. The legacy /user/* and /file/* routes
//     wrap payloads as {status, message, data}; the /api/v1/* routes return the
//     resource directly and signal errors with an HTTP status + {code, message}.
//     `unwrap()` normalises the first kind; the second is used as-is.
// ---------------------------------------------------------------------------

export const BASE_URL =
  (import.meta.env.VITE_API_BASE as string | undefined)?.replace(/\/+$/, '') ||
  'https://api.myfolder.com.cn'

export interface DevicePerceptionReport {
  deviceId: string
  streamId: string
  revision: number
  reportId: string
  receivedAt: string
  data: {
    schemaVersion: string
    generatedAt: string
    summary: string
    privacy: Record<string, boolean>
    modules: Record<string, { state: string; observedAt: string; ttlMs: number; ageMs: number | null; data: Record<string, unknown> }>
  }
}
export async function getDeviceReport(device: string, signal?: AbortSignal): Promise<DevicePerceptionReport> {
  const { data } = await http.get<DevicePerceptionReport>(`/api/v2/devices/${encodeURIComponent(device)}/report`, { signal })
  return data
}

export const http: AxiosInstance = axios.create({ baseURL: BASE_URL, timeout: 30_000 })

let authToken = ''
let deviceId = ''
let deviceToken = ''
let storageScope: { type: 'PRIVATE' | 'GROUP'; id: string } = { type: 'PRIVATE', id: '' }

export function setAuth(token: string) { authToken = token }
export function setDeviceCredentials(id: string, token: string) {
  deviceId = id
  deviceToken = token
}
export function setStorageScope(type: 'PRIVATE' | 'GROUP', id = '') {
  storageScope = { type, id }
}
export function clearCredentials() {
  authToken = ''
  deviceId = ''
  deviceToken = ''
}

http.interceptors.response.use(
  (response) => response,
  (error) => {
    const status = axios.isAxiosError(error) ? error.response?.status : 0
    const path = axios.isAxiosError(error) ? String(error.config?.url ?? '') : ''
    const authRequest = path.startsWith('/user/login') || path.startsWith('/user/signup') ||
      path.startsWith('/user/refresh') || path.startsWith('/user/oauth/')
    if (status === 401 && authToken && !authRequest) {
      authToken = ''
      window.dispatchEvent(new CustomEvent('myfolder:session-expired'))
    }
    return Promise.reject(error)
  },
)

http.interceptors.request.use((config) => {
  if (authToken) config.headers.Authorization = authToken
  const path = String(config.url ?? '')
  if (path.startsWith('/file/') || path.startsWith('/directory/')) {
    if (!config.headers['X-Storage-Scope']) config.headers['X-Storage-Scope'] = storageScope.type
    if (!config.headers['X-Storage-Scope-Id'] && config.headers['X-Storage-Scope'] === 'GROUP') {
      config.headers['X-Storage-Scope-Id'] = storageScope.id
    }
  }
  return config
})

export class ApiError extends Error {
  constructor(public code: string, message: string, public status = 0) {
    super(message)
  }
}

/** Headers required by every /api/v1/forwards route. */
function deviceHeaders(): Record<string, string> {
  if (!deviceId || !deviceToken) {
    throw new ApiError('DEVICE_NOT_REGISTERED', '本机尚未注册为设备，无法操作转发任务')
  }
  return { 'X-Device-Id': deviceId, 'X-Device-Token': deviceToken }
}

type Envelope<T> = { status: number; message: string; data: T }

/** Unwrap the legacy {status,message,data} envelope, raising on a non-200 status. */
function unwrap<T>(body: Envelope<T>): T {
  if (!body || typeof body !== 'object') throw new ApiError('INVALID_RESPONSE', '服务器响应格式异常')
  if (body.status !== 200) throw new ApiError('REQUEST_FAILED', body.message || '请求失败', body.status)
  return body.data
}

/** Normalise an axios rejection into an ApiError carrying the server's own code. */
export function toApiError(e: unknown): ApiError {
  if (e instanceof ApiError) return e
  if (axios.isAxiosError(e)) {
    const status = e.response?.status ?? 0
    const body = e.response?.data as
      | { code?: string; message?: string; error?: string }
      | undefined
    if (status === 0) return new ApiError('NETWORK_ERROR', '无法连接服务器，请检查网络', 0)
    // A Spring error page carries only `error: "Internal Server Error"`, which
    // tells the user nothing. Prefer the server's own message when it has one,
    // otherwise say plainly that the failure is server-side.
    const detail = body?.message
    if (detail) return new ApiError(body?.code || `HTTP_${status}`, detail, status)
    if (status >= 500) {
      return new ApiError(body?.code || `HTTP_${status}`, `服务器处理该请求时出错（${status}）`, status)
    }
    return new ApiError(body?.code || `HTTP_${status}`, body?.error || e.message, status)
  }
  return new ApiError('UNKNOWN', e instanceof Error ? e.message : String(e))
}

// ---------------------------------------------------------------------------
// Types (field names exactly as returned by the server)
// ---------------------------------------------------------------------------

export type DeviceType = 'PC' | 'MOBILE' | 'WEB'

export interface ServerDevice {
  deviceId: string
  userId: string
  deviceName: string
  deviceType: DeviceType
  os: string
  deviceAddress: string | null
  listenPort: number | null
  clientVersion: string
  createdAt: string
  lastSeenAt: string
  online: boolean
}

export interface DesktopUpdateManifest {
  protocolVersion: number
  platform: 'windows' | 'linux'
  architecture: string
  channel: 'stable' | 'beta'
  currentVersion: string
  latestVersion: string
  minimumSupportedVersion: string
  updateAvailable: boolean
  mandatory: boolean
  withdrawn: boolean
  rolloutPercentage: number
  rolloutEligible: boolean
  publishedAt: string
  releaseNotes: string
  downloadUrl: string
  fileName: string
  size: number
  sha256: string
  signatureUrl: string
  signatureAlgorithm: string
  publicKeyVersion: string
  deltaFromVersion: string
  deltaUrl: string
}

export interface FileEntry {
  type: 'File' | 'Directory'
  name: string
  path: string
  size?: number
  lastModified: string
}

export type UploadState =
  | 'PENDING' | 'UPLOADING' | 'VERIFYING' | 'COMPLETED' | 'CANCELLED' | 'FAILED'

export interface UploadTaskFile {
  path: string
  size: number
  sha256: string
  totalChunks: number
  state: UploadState
  completedChunks: number[]
  missingChunks: number[]
  failureReason: string | null
}

export interface UploadTask {
  uploadId: string
  scopeType: 'PRIVATE' | 'GROUP'
  scopeId: string | null
  targetPath: string
  state: UploadState
  chunkSize: number
  totalFiles: number
  totalBytes: number
  createdAt: string
  updatedAt: string
  failureReason: string | null
  files: UploadTaskFile[]
}

export type Channel = 'AUTO' | 'LAN' | 'P2P' | 'RELAY'
export type ForwardState =
  | 'OFFERED' | 'ACCEPTED' | 'TRANSFERRING' | 'COMPLETED' | 'CANCELLED' | 'FAILED' | 'REJECTED'

export interface ForwardFile { path: string; size: number; sha256: string }

export interface Forward {
  forwardId: string
  userId: string
  sourceDeviceId: string
  targetDeviceId: string
  destinationPath: string
  deleteSource: boolean
  channel: Channel
  relayUploadId: string | null
  files: ForwardFile[]
  totalBytes: number
  transferredBytes: number
  state: ForwardState
  createdAt: string
  updatedAt: string
  failureReason: string | null
}

// ---------------------------------------------------------------------------
// Auth v2 — short-lived access JWT + rotating, revocable refresh session.
// ---------------------------------------------------------------------------

export interface AuthSession {
  token: string
  accessToken: string
  refreshToken: string
  expiresIn: number
  refreshExpiresAt: string
  account: string
  email: string | null
}

export interface OAuthProviderStatus { provider: 'nyauth' | 'google' | 'github'; configured: boolean }
export interface OAuthBinding { provider: string; username: string | null; email: string | null; boundAt: string }
export interface AccountProfile { account: string; displayName: string; email: string | null; emailVerified: boolean; autoAcceptDeviceTransfers: boolean; oauthBindings: OAuthBinding[] }

export type GroupPermission = 'READ' | 'WRITE' | 'OWNER'
export interface GroupMember { account: string; displayName: string; permission: GroupPermission; joinedAt: string }
export interface StorageGroup {
  groupId: string
  name: string
  ownerAccount: string
  myPermission: GroupPermission
  createdAt: string
  members: GroupMember[]
}
export type FolderPermission = 'NONE' | 'READ' | 'WRITE' | 'MANAGE'
export interface FolderAcl { folderPath: string; account: string; displayName: string; permission: FolderPermission }
export interface StorageUsage { tier: 'FREE' | 'PREMIUM'; systemRole: 'USER' | 'SUPER_ADMIN'; usedBytes: number; limitBytes: number | null; availableBytes: number }

export type AgentTaskState =
  | 'CREATED' | 'DISPATCHED' | 'RECEIVED' | 'WAITING_APPROVAL' | 'ACCEPTED'
  | 'RUNNING' | 'SUCCEEDED' | 'FAILED' | 'CANCELLED' | 'TIMED_OUT' | 'REJECTED'

export interface AgentTask {
  taskId: string
  parentTaskId: string | null
  attemptNo: number
  accountId: string
  deviceId: string
  idempotencyKey: string
  traceId: string
  capability: string
  capabilityVersion: string
  riskLevel: 'LOW' | 'MEDIUM' | 'HIGH' | 'CRITICAL'
  approvalPolicy: 'AUTO' | 'ASK_ONCE' | 'ASK_EVERY_TIME' | 'DENY'
  createdByType: 'USER' | 'AI' | 'SYSTEM'
  createdById: string
  state: AgentTaskState
  payload: Record<string, unknown>
  result: Record<string, unknown> | null
  errorCode: string | null
  errorMessage: string | null
  deadline: string
  leaseOwner: string | null
  leaseExpiresAt: string | null
  createdAt: string
  updatedAt: string
}

export interface AgentTaskEvent {
  eventId: string
  taskId: string
  sequence: number
  traceId: string
  eventType: string
  state: AgentTaskState
  actorType: string
  actorId: string
  code: string | null
  message: string | null
  data: Record<string, unknown>
  createdAt: string
}

export interface AgentProfile {
  deviceId: string
  agentVersion: string
  desktopSessionState: string
  profile: Record<string, unknown>
  updatedAt: string
}

export interface AgentCapability {
  deviceId: string
  capability: string
  capabilityVersion: string
  available: boolean
  metadata: Record<string, unknown>
  updatedAt: string
}

export interface AgentProcess {
  pid: number
  parentPid: number
  name: string
  executable?: string
  current: boolean
}

export interface AgentService {
  name: string
  displayName: string
  state: 'RUNNING' | 'STOPPED' | 'FAILED' | 'START_PENDING' | 'STOP_PENDING' | 'PAUSED' | string
  nativeState: string | number
  subState?: string
  loadState?: string
  processId: number
  scope: 'SYSTEM' | 'USER'
  platform: 'WINDOWS' | 'LINUX'
  canStop: boolean
  canPause: boolean
  protected: boolean
}

export type AgentBuildToolName =
  | 'GIT' | 'CMAKE' | 'NINJA' | 'MAKE' | 'MSBUILD' | 'DOTNET' | 'JAVA' | 'JAVAC'
  | 'NODE' | 'NPM' | 'PYTHON' | 'CARGO' | 'RUSTC' | 'GO' | 'MAVEN' | 'GRADLE' | 'QMAKE'

export type AgentBuildSystem =
  | 'CMAKE' | 'NINJA' | 'MAKE' | 'MSBUILD' | 'DOTNET' | 'MAVEN'
  | 'GRADLE' | 'NPM' | 'CARGO' | 'GO' | 'QMAKE' | 'CUSTOM'

export interface AgentBuildTool {
  name: AgentBuildToolName
  available: boolean
  executable: string
  directExecutionSupported: boolean
  version?: string
  versionExitCode?: number
  versionTimedOut?: boolean
  versionError?: string
}

export interface AgentArtifactSignature {
  type: 'AUTHENTICODE' | 'PACKAGE_OR_DETACHED' | 'NONE' | 'NOT_CHECKED' | string
  status: 'VALID' | 'UNSIGNED' | 'INVALID' | 'UNVERIFIED' | 'NOT_APPLICABLE' | 'NOT_CHECKED' | string
  verifier: string
  nativeStatus?: string
  message?: string
}

export interface AgentArtifact {
  relativePath: string
  absolutePath: string
  name: string
  extension: string
  size: number
  modifiedAt: string
  sha256: string
  signature: AgentArtifactSignature
}

export interface AgentWorkspace {
  path: string
  label: string
  authorizedAt: string
}

export interface AgentWorkspaceLock {
  lockId: string
  paths: string[]
  ttlSeconds: number
  acquiredAt: string
  expiresAt: string
}

export interface AgentFileEntry {
  name: string
  path: string
  type: 'FILE' | 'DIRECTORY' | 'OTHER'
  size: number
  modifiedAt: string
  hidden: boolean
  symbolicLink: boolean
  readable: boolean
  writable: boolean
}

export interface AgentFileSearchResult {
  path: string
  name: string
  type: 'FILE' | 'DIRECTORY'
  size: number
  matchKinds: Array<'NAME' | 'CONTENT'>
  line: number
  preview: string
}

export interface AgentGitStatusEntry {
  index: string
  workTree: string
  path: string
  originalPath?: string
}

export interface AgentGitCommit {
  hash: string
  parents: string[]
  authorName: string
  authorEmail: string
  authoredAt: string
  subject: string
}

export type AuthorityPreset = 'STANDARD' | 'FULL_ACCESS' | 'FULL_TRUST' | 'SYSTEM_MODE'
export type AuthoritySessionStatus =
  | 'REQUESTED' | 'ACTIVATION_REQUIRED' | 'ACTIVE' | 'DENIED' | 'FAILED' | 'EXPIRED' | 'REVOKED'

export interface AuthoritySession {
  sessionId: string
  accountId: string
  controllerType: 'USER' | 'AI' | 'SYSTEM'
  controllerId: string
  deviceId: string
  preset: AuthorityPreset
  harnessPolicy: 'STANDARD' | 'FULL_ACCESS'
  osExecutor: 'USER' | 'ADMIN_SESSION' | 'SYSTEM_SERVICE'
  approvalPolicy: 'INTERACTIVE' | 'NEVER'
  lifetime: 'APP_SESSION' | 'PERSIST_ACROSS_RESTART'
  status: AuthoritySessionStatus
  revocationGeneration: number
  createdAt: string
  expiresAt: string | null
  revokedAt: string | null
}

export async function listAgentTasks(device = '', limit = 100): Promise<AgentTask[]> {
  const { data } = await http.get<AgentTask[]>('/api/v2/agent/tasks', {
    params: { deviceId: device || undefined, limit },
  })
  return Array.isArray(data) ? data : []
}

export async function createEchoTask(device: string, message: string,
                                     approvalPolicy: 'AUTO' | 'ASK_ONCE' = 'AUTO'): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'task.echo',
    capabilityVersion: '1.0',
    approvalPolicy,
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { message },
  })
  return data
}

export async function createProfileTask(device: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'device.get_profile',
    capabilityVersion: '1.0',
    approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: {},
  })
  return data
}

export async function createTerminalTask(device: string, command: string,
                                         shell: 'AUTO' | 'POWERSHELL' | 'CMD' | 'BASH' | 'SH' = 'AUTO',
                                         workingDirectory = '', timeoutMs = 60_000): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'terminal.execute',
    capabilityVersion: '1.0',
    approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + timeoutMs + 2 * 60_000).toISOString(),
    payload: {
      shell,
      command,
      workingDirectory: workingDirectory.trim(),
      timeoutMs,
      maxOutputBytes: 1024 * 1024,
    },
  })
  return data
}

export async function createProcessListTask(device: string, name = '', limit = 256): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'process.list',
    capabilityVersion: '1.0',
    approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { name: name.trim(), limit },
  })
  return data
}

export async function createProcessStartTask(device: string, program: string, arguments_: string[],
                                             workingDirectory = '', waitForExit = true,
                                             timeoutMs = 60_000): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'process.start',
    capabilityVersion: '1.0',
    approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + timeoutMs + 2 * 60_000).toISOString(),
    payload: {
      program: program.trim(), arguments: arguments_, workingDirectory: workingDirectory.trim(),
      waitForExit, timeoutMs, maxOutputBytes: 1024 * 1024,
    },
  })
  return data
}

export async function createProcessTerminateTask(device: string, pid: number,
                                                 force = false): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'process.terminate',
    capabilityVersion: '1.0',
    approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { pid, force },
  })
  return data
}

export async function createServiceListTask(
  device: string, query = '',
  state: 'ALL' | 'RUNNING' | 'STOPPED' | 'FAILED' | 'START_PENDING' | 'STOP_PENDING' | 'PAUSED' = 'ALL',
  scope: 'SYSTEM' | 'USER' = 'SYSTEM', limit = 256,
): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'service.list',
    capabilityVersion: '1.0',
    approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { query: query.trim(), state, scope, limit },
  })
  return data
}

export async function createServiceControlTask(
  device: string, name: string, action: 'START' | 'STOP' | 'RESTART',
  scope: 'SYSTEM' | 'USER' = 'SYSTEM', waitTimeoutMs = 30_000,
): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'service.control',
    capabilityVersion: '1.0',
    approvalPolicy: 'ASK_EVERY_TIME',
    deadline: new Date(Date.now() + waitTimeoutMs + 2 * 60_000).toISOString(),
    payload: { name: name.trim(), action, scope, waitTimeoutMs },
  })
  return data
}

export interface DesktopBounds {
  x: number; y: number; width: number; height: number
}

export interface AgentDesktopWindow {
  windowId: string
  title: string
  className: string
  processId: number
  bounds: DesktopBounds
  clientBounds: DesktopBounds
  displayId: string
  dpi: number
  minimized: boolean
  maximized: boolean
  foreground: boolean
  canActivate: boolean
}

export interface AgentDesktopDisplay {
  displayId: string
  primary: boolean
  bounds: DesktopBounds
  workArea: DesktopBounds
  rotationDegrees?: number
  refreshHz?: number
}

export type DesktopKey = 'ENTER' | 'TAB' | 'ESCAPE' | 'BACKSPACE' | 'DELETE'
  | 'UP' | 'DOWN' | 'LEFT' | 'RIGHT' | 'HOME' | 'END' | 'PAGE_UP' | 'PAGE_DOWN'
export type DesktopMouseKind = 'MOVE' | 'DOUBLE_CLICK' | 'SCROLL'

export async function createDesktopObservationTask(
  device: string, capability: 'desktop.list_displays' | 'desktop.capture_display' | 'desktop.list_windows' | 'desktop.activate_window' | 'desktop.set_window_state' | 'desktop.click_window' | 'desktop.mouse_action' | 'desktop.type_text' | 'desktop.press_key' | 'ui.snapshot_tree' | 'ui.find_controls',
  payload: { query?: string; limit?: number; windowId?: string; displayId?: string; maxWidth?: number; maxDepth?: number; maxNodes?: number; maxMatches?: number; name?: string; automationId?: string; controlType?: number; state?: 'MINIMIZE' | 'MAXIMIZE' | 'RESTORE'; x?: number; y?: number; text?: string; key?: DesktopKey; kind?: DesktopMouseKind; steps?: number } = {},
): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device, idempotencyKey: crypto.randomUUID(), capability, capabilityVersion: '1.0',
    approvalPolicy: capability === 'desktop.activate_window' || capability === 'desktop.set_window_state'
      || capability === 'desktop.click_window' || capability === 'desktop.type_text'
      || capability === 'desktop.press_key' || capability === 'desktop.mouse_action'
      || capability === 'desktop.capture_display' || capability === 'ui.snapshot_tree'
      || capability === 'ui.find_controls' ? 'ASK_ONCE' : 'AUTO',
    deadline: new Date(Date.now() + 60_000).toISOString(), payload,
  })
  return data
}

export async function createDesktopOpenTask(
  device: string, targetType: 'FILE' | 'DIRECTORY' | 'URL', target: string,
  application = '', arguments_: string[] = [], workingDirectory = '',
): Promise<AgentTask> {
  const payload: Record<string, unknown> = { targetType, target: target.trim() }
  if (application.trim()) {
    payload.application = application.trim()
    payload.arguments = arguments_
    if (workingDirectory.trim()) payload.workingDirectory = workingDirectory.trim()
  }
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'desktop.open',
    capabilityVersion: '1.0',
    approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload,
  })
  return data
}

export async function createBuildEnvironmentTask(
  device: string, workingDirectory = '', tools: AgentBuildToolName[] = [], probeTimeoutMs = 3000,
): Promise<AgentTask> {
  const payload: Record<string, unknown> = { tools, probeTimeoutMs }
  if (workingDirectory.trim()) payload.workingDirectory = workingDirectory.trim()
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'build.environment.snapshot',
    capabilityVersion: '1.0',
    approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 10 * 60_000).toISOString(),
    payload,
  })
  return data
}

export async function createBuildTask(
  device: string, buildSystem: AgentBuildSystem, workingDirectory: string,
  arguments_: string[] = [], program = '', timeoutMs = 600_000,
): Promise<AgentTask> {
  const payload: Record<string, unknown> = {
    buildSystem, workingDirectory: workingDirectory.trim(), arguments: arguments_,
    timeoutMs, maxOutputBytes: 1024 * 1024,
  }
  if (buildSystem === 'CUSTOM') payload.program = program.trim()
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'build.execute',
    capabilityVersion: '1.0',
    approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + timeoutMs + 2 * 60_000).toISOString(),
    payload,
  })
  return data
}

export async function createArtifactManifestTask(
  device: string, rootDirectory: string, paths: string[], includeSignature = true,
  requireValidSignature = false, maximumTotalBytes = 100 * 1024 * 1024 * 1024,
): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'artifact.manifest',
    capabilityVersion: '1.0',
    approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 60 * 60_000).toISOString(),
    payload: {
      rootDirectory: rootDirectory.trim(), paths, includeSignature,
      requireValidSignature, maximumTotalBytes,
    },
  })
  return data
}

export async function createArtifactSendTask(
  device: string, rootDirectory: string, paths: string[], targetDeviceId: string,
  destinationPath: string, expectedManifestSha256 = '', includeSignature = true,
  requireValidSignature = false, maximumTotalBytes = 100 * 1024 * 1024 * 1024,
): Promise<AgentTask> {
  const payload: Record<string, unknown> = {
    rootDirectory: rootDirectory.trim(), paths, targetDeviceId: targetDeviceId.trim(),
    destinationPath: destinationPath.trim(), includeSignature,
    requireValidSignature, maximumTotalBytes,
  }
  if (expectedManifestSha256.trim()) payload.expectedManifestSha256 = expectedManifestSha256.trim()
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'artifact.send',
    capabilityVersion: '1.0',
    approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 24 * 60 * 60_000).toISOString(),
    payload,
  })
  return data
}

export async function createApplicationPackageTask(
  device: string, operation: 'INSTALL' | 'REPAIR', packagePath: string,
  expectedSha256: string, requireValidSignature = true, waitWarningMs = 600_000,
): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: operation === 'INSTALL' ? 'app.install' : 'app.repair',
    capabilityVersion: '1.0',
    approvalPolicy: 'ASK_EVERY_TIME',
    deadline: new Date(Date.now() + 24 * 60 * 60_000).toISOString(),
    payload: {
      packagePath: packagePath.trim(), expectedSha256: expectedSha256.trim(),
      requireValidSignature, waitWarningMs,
    },
  })
  return data
}

export async function createApplicationUninstallTask(
  device: string, packageId: string, waitWarningMs = 600_000,
): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'app.uninstall',
    capabilityVersion: '1.0',
    approvalPolicy: 'ASK_EVERY_TIME',
    deadline: new Date(Date.now() + 24 * 60 * 60_000).toISOString(),
    payload: { packageId: packageId.trim(), waitWarningMs },
  })
  return data
}

export async function createWorkspaceAuthorizeTask(device: string, path: string,
                                                    label = ''): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'workspace.authorize',
    capabilityVersion: '1.0',
    approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { path: path.trim(), label: label.trim() },
  })
  return data
}

export async function createWorkspaceRevokeTask(device: string, path: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'workspace.revoke',
    capabilityVersion: '1.0',
    approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { path: path.trim() },
  })
  return data
}

export async function createWorkspaceListTask(device: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'workspace.list',
    capabilityVersion: '1.0',
    approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: {},
  })
  return data
}

export async function createWorkspaceLockAcquireTask(device: string, paths: string[],
                                                      ttlSeconds = 300): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device, idempotencyKey: crypto.randomUUID(),
    capability: 'workspace.lock.acquire', capabilityVersion: '1.0', approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { paths: paths.map((path) => path.trim()), ttlSeconds },
  })
  return data
}

export async function createWorkspaceLockReleaseTask(device: string,
                                                      lockId: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device, idempotencyKey: crypto.randomUUID(),
    capability: 'workspace.lock.release', capabilityVersion: '1.0', approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { lockId: lockId.trim() },
  })
  return data
}

export async function createWorkspaceLockListTask(device: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device, idempotencyKey: crypto.randomUUID(),
    capability: 'workspace.lock.list', capabilityVersion: '1.0', approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(), payload: {},
  })
  return data
}

export async function createFileListTask(device: string, path: string,
                                         maxEntries = 500): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'file.list',
    capabilityVersion: '1.0',
    approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { path: path.trim(), maxEntries },
  })
  return data
}

export async function createFileReadTask(device: string, path: string,
                                         encoding: 'AUTO' | 'TEXT' | 'BASE64' = 'AUTO',
                                         maxBytes = 1024 * 1024): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'file.read',
    capabilityVersion: '1.0',
    approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { path: path.trim(), encoding, maxBytes },
  })
  return data
}

export async function createFileHashTask(device: string, path: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'file.hash',
    capabilityVersion: '1.0',
    approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 30 * 60_000).toISOString(),
    payload: { path: path.trim(), algorithm: 'SHA256' },
  })
  return data
}

export async function createFileSearchTask(device: string, root: string, query: string,
                                           mode: 'NAME' | 'CONTENT' | 'BOTH' = 'BOTH'): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'file.search',
    capabilityVersion: '1.0',
    approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 10 * 60_000).toISOString(),
    payload: { root: root.trim(), query: query.trim(), mode, recursive: true,
      maxResults: 200, maxFiles: 2000, maxDepth: 16 },
  })
  return data
}

export async function createFileWriteTask(device: string, path: string, content: string,
                                          overwrite = false, expectedSha256 = '',
                                          workspaceLockId = ''): Promise<AgentTask> {
  const payload: Record<string, unknown> = {
    path: path.trim(), content, encoding: 'TEXT', overwrite,
  }
  if (expectedSha256.trim()) payload.expectedSha256 = expectedSha256.trim()
  if (workspaceLockId.trim()) payload.workspaceLockId = workspaceLockId.trim()
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'file.write', capabilityVersion: '1.0', approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 10 * 60_000).toISOString(), payload,
  })
  return data
}

export async function createFileApplyPatchTask(device: string, path: string, patch: string,
                                               expectedSha256: string,
                                               workspaceLockId = ''): Promise<AgentTask> {
  const payload: Record<string, unknown> = {
    path: path.trim(), patch, expectedSha256: expectedSha256.trim(),
  }
  if (workspaceLockId.trim()) payload.workspaceLockId = workspaceLockId.trim()
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'file.apply_patch', capabilityVersion: '1.0', approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 10 * 60_000).toISOString(),
    payload,
  })
  return data
}

export async function createFileMkdirTask(device: string, path: string,
                                          workspaceLockId = ''): Promise<AgentTask> {
  const payload: Record<string, unknown> = { path: path.trim() }
  if (workspaceLockId.trim()) payload.workspaceLockId = workspaceLockId.trim()
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'file.mkdir', capabilityVersion: '1.0', approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(), payload,
  })
  return data
}

export async function createFileCopyTask(device: string, source: string,
                                         destination: string,
                                         workspaceLockId = ''): Promise<AgentTask> {
  const payload: Record<string, unknown> = {
    source: source.trim(), destination: destination.trim(), overwrite: false,
  }
  if (workspaceLockId.trim()) payload.workspaceLockId = workspaceLockId.trim()
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'file.copy', capabilityVersion: '1.0', approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 30 * 60_000).toISOString(),
    payload,
  })
  return data
}

export async function createFileMoveTask(device: string, source: string,
                                         destination: string,
                                         workspaceLockId = ''): Promise<AgentTask> {
  const payload: Record<string, unknown> = {
    source: source.trim(), destination: destination.trim(),
  }
  if (workspaceLockId.trim()) payload.workspaceLockId = workspaceLockId.trim()
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'file.move', capabilityVersion: '1.0', approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 30 * 60_000).toISOString(),
    payload,
  })
  return data
}

export async function createFileDeleteTask(device: string, path: string,
                                           recursive = false,
                                           workspaceLockId = ''): Promise<AgentTask> {
  const payload: Record<string, unknown> = { path: path.trim(), recursive }
  if (workspaceLockId.trim()) payload.workspaceLockId = workspaceLockId.trim()
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device,
    idempotencyKey: crypto.randomUUID(),
    capability: 'file.delete', capabilityVersion: '1.0', approvalPolicy: 'ASK_EVERY_TIME',
    deadline: new Date(Date.now() + 10 * 60_000).toISOString(),
    payload,
  })
  return data
}

export async function createGitStatusTask(device: string, repository: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device, idempotencyKey: crypto.randomUUID(),
    capability: 'git.status', capabilityVersion: '1.0', approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { repository: repository.trim(), includeUntracked: true, maxEntries: 500 },
  })
  return data
}

export async function createGitDiffTask(device: string, repository: string, staged = false,
                                        paths: string[] = []): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device, idempotencyKey: crypto.randomUUID(),
    capability: 'git.diff', capabilityVersion: '1.0', approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { repository: repository.trim(), staged, paths, contextLines: 3,
      maxOutputBytes: 1024 * 1024 },
  })
  return data
}

export async function createGitLogTask(device: string, repository: string, ref = '',
                                       maxCount = 20): Promise<AgentTask> {
  const payload: Record<string, unknown> = { repository: repository.trim(), maxCount }
  if (ref.trim()) payload.ref = ref.trim()
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device, idempotencyKey: crypto.randomUUID(),
    capability: 'git.log', capabilityVersion: '1.0', approvalPolicy: 'AUTO',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(), payload,
  })
  return data
}

export async function createGitBranchTask(device: string, repository: string, branch: string,
                                          expectedHead: string,
                                          workspaceLockId: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device, idempotencyKey: crypto.randomUUID(),
    capability: 'git.branch.create', capabilityVersion: '1.0', approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 5 * 60_000).toISOString(),
    payload: { repository: repository.trim(), branch: branch.trim(),
      expectedHead: expectedHead.trim(), workspaceLockId: workspaceLockId.trim() },
  })
  return data
}

export async function createGitCommitTask(device: string, repository: string, message: string,
                                          paths: string[], expectedHead: string,
                                          workspaceLockId: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>('/api/v2/agent/tasks', {
    deviceId: device, idempotencyKey: crypto.randomUUID(),
    capability: 'git.commit', capabilityVersion: '1.0', approvalPolicy: 'ASK_ONCE',
    deadline: new Date(Date.now() + 10 * 60_000).toISOString(),
    payload: { repository: repository.trim(), message, paths,
      expectedHead: expectedHead.trim(), workspaceLockId: workspaceLockId.trim() },
  })
  return data
}

export async function getAgentTaskEvents(taskId: string): Promise<AgentTaskEvent[]> {
  const { data } = await http.get<AgentTaskEvent[]>(`/api/v2/agent/tasks/${encodeURIComponent(taskId)}/events`)
  return Array.isArray(data) ? data : []
}

export async function approveAgentTask(taskId: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>(`/api/v2/agent/tasks/${encodeURIComponent(taskId)}/approve`)
  return data
}

export async function cancelAgentTask(taskId: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>(`/api/v2/agent/tasks/${encodeURIComponent(taskId)}/cancel`)
  return data
}

export async function retryAgentTask(taskId: string): Promise<AgentTask> {
  const { data } = await http.post<AgentTask>(`/api/v2/agent/tasks/${encodeURIComponent(taskId)}/retry`, {
    idempotencyKey: crypto.randomUUID(),
  })
  return data
}

export async function getAgentProfile(device: string): Promise<AgentProfile> {
  const { data } = await http.get<AgentProfile>(`/api/v2/devices/${encodeURIComponent(device)}/profile`)
  return data
}

export async function getAgentCapabilities(device: string): Promise<AgentCapability[]> {
  const { data } = await http.get<AgentCapability[]>(`/api/v2/devices/${encodeURIComponent(device)}/capabilities`)
  return Array.isArray(data) ? data : []
}

export async function listAuthoritySessions(device = '', limit = 50): Promise<AuthoritySession[]> {
  const { data } = await http.get<AuthoritySession[]>('/api/v2/authority-sessions', {
    params: { deviceId: device || undefined, limit },
  })
  return Array.isArray(data) ? data : []
}

export async function createAuthoritySession(deviceId: string,
                                             preset: AuthorityPreset): Promise<AuthoritySession> {
  const { data } = await http.post<AuthoritySession>('/api/v2/authority-sessions', {
    deviceId,
    preset,
    expiresAt: new Date(Date.now() + 60 * 60_000).toISOString(),
  })
  return data
}

export async function revokeAuthoritySession(sessionId: string): Promise<AuthoritySession> {
  const { data } = await http.post<AuthoritySession>(
    `/api/v2/authority-sessions/${encodeURIComponent(sessionId)}/revoke`,
  )
  return data
}

export async function login(account: string, password: string): Promise<AuthSession> {
  const { data } = await http.post<Envelope<AuthSession>>('/user/login', { account, password, clientType: 'WEB' })
  return unwrap(data)
}

export async function signup(account: string, password: string, email: string, emailCode: string): Promise<AuthSession> {
  const { data } = await http.post<Envelope<AuthSession>>('/user/signup', {
    account, password, email, emailCode, clientType: 'WEB',
  })
  return unwrap(data)
}

export async function sendEmailCode(email: string, purpose: 'REGISTER' | 'RESET_PASSWORD' | 'SENSITIVE' | 'BIND_EMAIL'): Promise<string> {
  const { data } = await http.post<Envelope<{ expiresAt: string }>>('/user/email/code', { email, purpose })
  return unwrap(data).expiresAt
}

export async function resetPassword(email: string, code: string, newPassword: string): Promise<void> {
  const { data } = await http.post<Envelope<null>>('/user/password/reset', { email, code, newPassword })
  unwrap(data)
}

export async function refreshAuth(refreshToken: string): Promise<AuthSession> {
  const { data } = await http.post<Envelope<AuthSession>>('/user/refresh', { refreshToken, clientType: 'WEB' })
  return unwrap(data)
}

export async function logoutAuth(refreshToken: string): Promise<void> {
  const { data } = await http.post<Envelope<null>>('/user/logout', { refreshToken })
  unwrap(data)
}

export async function getAccountProfile(): Promise<AccountProfile> {
  const { data } = await http.get<Envelope<AccountProfile>>('/user/me')
  return unwrap(data)
}

export async function updateDisplayName(displayName: string): Promise<AccountProfile> {
  const { data } = await http.patch<Envelope<AccountProfile>>('/user/me/display-name', { displayName })
  return unwrap(data)
}

export async function updateTransferPreferences(autoAcceptDeviceTransfers: boolean): Promise<AccountProfile> {
  const { data } = await http.patch<Envelope<AccountProfile>>('/user/me/transfer-preferences', { autoAcceptDeviceTransfers })
  return unwrap(data)
}

export async function getOAuthProviders(): Promise<OAuthProviderStatus[]> {
  const { data } = await http.get<Envelope<OAuthProviderStatus[]>>('/user/oauth/providers')
  return unwrap(data)
}

export async function startOAuth(provider: string, link = false, verificationToken = ''): Promise<string> {
  const returnUri = `${window.location.origin}/oauth/callback`
  const { data } = await http.post<Envelope<{ authorizationUrl: string }>>(
    `/user/oauth/${provider}/start`, { clientType: 'WEB', returnUri, link },
    verificationToken ? { headers: { 'X-Verification-Token': verificationToken } } : undefined,
  )
  return unwrap(data).authorizationUrl
}

export async function exchangeOAuth(code: string): Promise<AuthSession> {
  const { data } = await http.post<Envelope<AuthSession>>('/user/oauth/exchange', { code, clientType: 'WEB' })
  return unwrap(data)
}

export async function verifySensitive(code: string, action: string): Promise<string> {
  const { data } = await http.post<Envelope<{ token: string }>>('/user/sensitive/verify', { code, action })
  return unwrap(data).token
}

export async function unlinkOAuth(provider: string): Promise<void> {
  const { data } = await http.delete<Envelope<null>>(`/user/oauth/${provider}`)
  unwrap(data)
}

export async function listGroups(): Promise<StorageGroup[]> {
  const { data } = await http.get<Envelope<StorageGroup[]>>('/api/v1/groups')
  return unwrap(data) ?? []
}

export async function createGroup(name: string): Promise<StorageGroup> {
  const { data } = await http.post<Envelope<StorageGroup>>('/api/v1/groups', { name })
  return unwrap(data)
}

export async function renameGroup(groupId: string, name: string): Promise<StorageGroup> {
  const { data } = await http.patch<Envelope<StorageGroup>>(`/api/v1/groups/${encodeURIComponent(groupId)}`, { name })
  return unwrap(data)
}

export async function deleteGroup(groupId: string): Promise<void> {
  const { data } = await http.delete<Envelope<null>>(`/api/v1/groups/${encodeURIComponent(groupId)}`)
  unwrap(data)
}

export async function addGroupMember(groupId: string, email: string, permission: 'READ' | 'WRITE'): Promise<StorageGroup> {
  const { data } = await http.post<Envelope<StorageGroup>>(`/api/v1/groups/${encodeURIComponent(groupId)}/members`, { email, permission })
  return unwrap(data)
}

export async function leaveGroup(groupId: string): Promise<void> {
  const { data } = await http.post<Envelope<null>>(`/api/v1/groups/${encodeURIComponent(groupId)}/leave`)
  unwrap(data)
}

export async function updateGroupMember(groupId: string, account: string, permission: 'READ' | 'WRITE'): Promise<StorageGroup> {
  const { data } = await http.patch<Envelope<StorageGroup>>(`/api/v1/groups/${encodeURIComponent(groupId)}/members/${encodeURIComponent(account)}`, { permission })
  return unwrap(data)
}

export async function removeGroupMember(groupId: string, account: string): Promise<void> {
  const { data } = await http.delete<Envelope<null>>(`/api/v1/groups/${encodeURIComponent(groupId)}/members/${encodeURIComponent(account)}`)
  unwrap(data)
}

export async function getFolderAcl(groupId: string, folderPath: string): Promise<FolderAcl[]> {
  const { data } = await http.get<Envelope<FolderAcl[]>>(`/api/v1/groups/${encodeURIComponent(groupId)}/acl`, { params: { folderPath } })
  return unwrap(data) ?? []
}
export async function setFolderAcl(groupId: string, folderPath: string, account: string, permission: FolderPermission): Promise<FolderAcl[]> {
  const { data } = await http.put<Envelope<FolderAcl[]>>(`/api/v1/groups/${encodeURIComponent(groupId)}/acl`, { folderPath, account, permission })
  return unwrap(data) ?? []
}
export async function removeFolderAcl(groupId: string, folderPath: string, account: string): Promise<void> {
  const { data } = await http.delete<Envelope<null>>(`/api/v1/groups/${encodeURIComponent(groupId)}/acl/${encodeURIComponent(account)}`, { params: { folderPath } })
  unwrap(data)
}
export async function getStorageUsage(): Promise<StorageUsage> {
  const { data } = await http.get<Envelope<StorageUsage>>('/user/me/storage')
  return unwrap(data)
}

// ---------------------------------------------------------------------------
// Files  —  legacy envelope routes
// ---------------------------------------------------------------------------

/** POST /file/getfilelist {directoryPath} — "" is the account root. */
export async function listFiles(directoryPath: string): Promise<FileEntry[]> {
  const { data } = await http.post<Envelope<FileEntry[]>>('/file/getfilelist', { directoryPath })
  return unwrap(data) ?? []
}

export async function listScopedFiles(directoryPath: string, type: 'PRIVATE' | 'GROUP', id = ''): Promise<FileEntry[]> {
  const headers: Record<string, string> = { 'X-Storage-Scope': type }
  if (type === 'GROUP') headers['X-Storage-Scope-Id'] = id
  const { data } = await http.post<Envelope<FileEntry[]>>('/file/getfilelist', { directoryPath }, { headers })
  return unwrap(data) ?? []
}

export async function movePrivatePathsToGroup(sourcePaths: string[], groupId: string, targetDirectory: string): Promise<void> {
  const { data } = await http.post<Envelope<Envelope<string>[]>>('/file/move-to-group', {
    sourcePaths, groupId, targetDirectory,
  })
  unwrap(data)
}

export async function copyPrivatePathsToGroup(sourcePaths: string[], groupId: string, targetDirectory: string): Promise<void> {
  const { data } = await http.post<Envelope<Envelope<string>[]>>('/file/copy-to-group', {
    groupId,
    targetDirectory,
    sourcePaths,
  })
  unwrap(data)
}

/** POST /file/createfolder {path} — the key is `path`, NOT `directoryPath`. */
export async function createFolder(path: string): Promise<void> {
  const { data } = await http.post<Envelope<null>>('/file/createfolder', { path })
  unwrap(data)
}

/**
 * POST /file/move [{targetPath,newPath}] — rename or relocate.
 *
 * The server's field names are misleading: `targetPath` is the SOURCE and
 * `newPath` is the destination. This wrapper takes (from, to) instead.
 *
 * Verified against the deployed server:
 *   - rename within a directory            -> 200
 *   - destination already exists           -> 200 and the destination is
 *     SILENTLY OVERWRITTEN (Files.move REPLACE_EXISTING). Callers must check
 *     for a collision first; the server will not stop you losing data.
 *   - destination's parent does not exist  -> 404 FILE_NOT_FOUND (no mkdir -p)
 *   - source does not exist                -> 404 FILE_NOT_FOUND
 *   - destination outside the root          -> 400 INVALID_PATH
 *
 * Not atomic: a batch aborts on the first failure without rolling back.
 */
export async function movePaths(
  moves: { from: string; to: string }[],
): Promise<{ path: string; ok: boolean; message: string }[]> {
  const body = moves.map((m) => ({ targetPath: m.from, newPath: m.to }))
  const { data } = await http.post<Envelope<Envelope<string>[]>>('/file/move', body)
  const results = unwrap(data) ?? []
  return results.map((r) => ({ path: r.data, ok: r.status === 200, message: r.message }))
}

/**
 * POST /file/copy [{targetPath,newPath}] — copy a file or a directory tree.
 *
 * Same (from, to) normalisation and the same overwrite hazard as movePaths.
 * Additionally: copying a directory into itself -> 400 INVALID_TARGET.
 */
export async function copyPaths(
  copies: { from: string; to: string }[],
): Promise<{ path: string; ok: boolean; message: string }[]> {
  const body = copies.map((c) => ({ targetPath: c.from, newPath: c.to }))
  const { data } = await http.post<Envelope<Envelope<string>[]>>('/file/copy', body)
  const results = unwrap(data) ?? []
  return results.map((r) => ({ path: r.data, ok: r.status === 200, message: r.message }))
}

/**
 * POST /file/delete [{deletePath}] — body is an ARRAY.
 *
 * Verified against the deployed server: files and directories (recursively) both
 * return 200 with a per-item envelope; a missing path is 404 FILE_NOT_FOUND and
 * a path outside the root is 400 INVALID_PATH.
 *
 * Not atomic: the server deletes items in order and aborts on the first failure,
 * so earlier items stay deleted while the response is an error. The caller must
 * re-list rather than assume nothing happened.
 */
export interface DeleteResult {
  path: string
  ok: boolean
  message: string
}

export async function deletePaths(paths: string[]): Promise<DeleteResult[]> {
  const body = paths.map((p) => ({ deletePath: p }))
  const { data } = await http.post<Envelope<Envelope<string>[]>>('/file/delete', body)
  const results = unwrap(data) ?? []
  return results.map((r) => ({ path: r.data, ok: r.status === 200, message: r.message }))
}

/** Prefer RFC 5987 filename*, fall back to the quoted form (skip RFC 2047 blobs). */
function filenameFrom(disposition: string): string {
  const star = /filename\*=UTF-8''([^;]+)/i.exec(disposition)
  if (star) { try { return decodeURIComponent(star[1]) } catch { /* fall through */ } }
  const plain = /filename="?([^";]+)"?/i.exec(disposition)
  if (plain && !plain[1].startsWith('=?')) return plain[1]
  return ''
}

/** Authenticated download. Blob-based so the JWT header can be attached. */
export async function downloadFile(
  filePath: string,
  onProgress?: (loaded: number, total: number) => void,
): Promise<{ blob: Blob; filename: string }> {
  const res = await http.get<Blob>('/file/downloadfile', {
    params: { filePathS: filePath },
    responseType: 'blob',
    onDownloadProgress: (e) => onProgress?.(e.loaded, e.total ?? 0),
  })
  const disposition = String(res.headers['content-disposition'] ?? '')
  return {
    blob: res.data,
    filename: filenameFrom(disposition) || filePath.split('/').pop() || 'download',
  }
}

/**
 * GET /directory/downloaddirectory?directoryPathS=… — the folder as a ZIP.
 *
 * Verified against the deployed server: returns a real ZIP stream (PK magic),
 * `Content-Disposition: attachment; filename="<name>.zip"`, and the response
 * does expose Content-Disposition via Access-Control-Expose-Headers.
 *
 * The name is percent-encoded with Java's URLEncoder rather than RFC 5987, so
 * spaces arrive as '+' and non-ASCII as %XX. Decode it here; fall back to the
 * path's last segment if anything about the header looks wrong.
 */
export async function downloadDirectory(
  directoryPath: string,
  onProgress?: (loaded: number, total: number) => void,
): Promise<{ blob: Blob; filename: string }> {
  const res = await http.get<Blob>('/directory/downloaddirectory', {
    params: { directoryPathS: directoryPath },
    responseType: 'blob',
    onDownloadProgress: (e) => onProgress?.(e.loaded, e.total ?? 0),
  })
  const raw = filenameFrom(String(res.headers['content-disposition'] ?? ''))
  let name = ''
  if (raw) {
    try {
      name = decodeURIComponent(raw.replace(/\+/g, ' '))
    } catch {
      name = raw
    }
  }
  const fallback = `${directoryPath.split('/').filter(Boolean).pop() || 'files'}.zip`
  return { blob: res.data, filename: name || fallback }
}

// ---------------------------------------------------------------------------
// Devices  —  /api/v1/devices
// ---------------------------------------------------------------------------

export async function listDevices(): Promise<ServerDevice[]> {
  const { data } = await http.get<ServerDevice[]>('/api/v1/devices')
  return Array.isArray(data) ? data : []
}

export async function registerDevice(body: {
  deviceId: string
  deviceName: string
  deviceType: DeviceType
  os: string
  clientVersion: string
  deviceAddress?: string
}): Promise<{ device: ServerDevice; deviceToken: string }> {
  const { data } = await http.post<{ device: ServerDevice; deviceToken: string }>(
    '/api/v1/devices', body,
  )
  return data
}

export async function heartbeat(id: string, clientVersion: string): Promise<void> {
  await http.post(`/api/v1/devices/${encodeURIComponent(id)}/heartbeat`, { clientVersion })
}

export async function unregisterDevice(id: string): Promise<void> {
  await http.delete(`/api/v1/devices/${encodeURIComponent(id)}`)
}

/** Public desktop release metadata. Desktop clients use the same contract for automatic updates. */
export async function getDesktopUpdateManifest(
  platform: 'windows' | 'linux',
  channel: 'stable' | 'beta' = 'stable',
  currentVersion = '0.0.0',
): Promise<DesktopUpdateManifest> {
  const { data } = await http.get<DesktopUpdateManifest>('/api/v1/updates/desktop', {
    params: { platform, arch: 'x64', channel, currentVersion, protocolVersion: 1 },
  })
  return data
}

// ---------------------------------------------------------------------------
// Upload  —  /file/uploadfile
//
// Finalisation is a two-stage handshake and BOTH stages are mandatory:
//   PUT all chunks -> POST /files/complete (per file: verifies the whole-file
//   SHA-256 and moves it out of staging) -> POST /complete (seals the task).
// Skipping /files/complete makes /complete return 409 FILE_INCOMPLETE even when
// missingChunks is empty: empty chunks means "all parts arrived", not "verified".
// ---------------------------------------------------------------------------

export const DEFAULT_CHUNK_SIZE = 4 * 1024 * 1024
const UPLOAD_TASKS_PATH = '/file/uploadfile'

export async function createUploadTask(body: {
  targetPath: string
  chunkSize: number
  totalFiles: number
  totalBytes: number
  files: { path: string; size: number; sha256: string; totalChunks: number }[]
}): Promise<UploadTask> {
  const { data } = await http.post<UploadTask>(UPLOAD_TASKS_PATH, {
    ...body,
    scopeType: storageScope.type,
    scopeId: storageScope.type === 'GROUP' ? storageScope.id : null,
  })
  return data
}

export async function getUploadTask(uploadId: string): Promise<UploadTask> {
  const { data } = await http.get<UploadTask>(
    `${UPLOAD_TASKS_PATH}/${encodeURIComponent(uploadId)}`,
  )
  return data
}

export async function putChunk(args: {
  uploadId: string
  chunkIndex: number
  filePath: string
  chunkSha256: string
  rangeStart: number
  rangeEnd: number
  fileSize: number
  body: ArrayBuffer
  signal?: AbortSignal
  onProgress?: (loaded: number) => void
}): Promise<UploadTask> {
  const { data } = await http.put<UploadTask>(
    `${UPLOAD_TASKS_PATH}/${encodeURIComponent(args.uploadId)}/chunks/${args.chunkIndex}`,
    args.body,
    {
      headers: {
        'Content-Type': 'application/octet-stream',
        'X-File-Path': encodeURIComponent(args.filePath),
        'X-Chunk-SHA256': args.chunkSha256,
        'Content-Range': `bytes ${args.rangeStart}-${args.rangeEnd}/${args.fileSize}`,
      },
      signal: args.signal,
      onUploadProgress: (e) => args.onProgress?.(e.loaded),
    },
  )
  return data
}

export async function completeUploadFile(uploadId: string, filePath: string): Promise<UploadTask> {
  const { data } = await http.post<UploadTask>(
    `${UPLOAD_TASKS_PATH}/${encodeURIComponent(uploadId)}/files/complete`,
    { filePath },
  )
  return data
}

export async function completeUploadTask(uploadId: string): Promise<UploadTask> {
  const { data } = await http.post<UploadTask>(
    `${UPLOAD_TASKS_PATH}/${encodeURIComponent(uploadId)}/complete`, {},
  )
  return data
}

export async function cancelUploadTask(uploadId: string): Promise<UploadTask> {
  const { data } = await http.delete<UploadTask>(
    `${UPLOAD_TASKS_PATH}/${encodeURIComponent(uploadId)}`,
  )
  return data
}

// ---------------------------------------------------------------------------
// Forwards  —  /api/v1/forwards (all require the device headers)
//
// The server enforces X-Device-Id === sourceDeviceId on create, which is why a
// web client that never registers cannot create or list its own forwards.
// accept/start/progress/complete are receiver-side actions and return 404 for
// the source device, so they are deliberately not exposed here.
// ---------------------------------------------------------------------------

export async function listForwards(): Promise<Forward[]> {
  const { data } = await http.get<Forward[]>('/api/v1/forwards', { headers: deviceHeaders() })
  return Array.isArray(data) ? data : []
}

/** Account-wide ledger, including transfers performed by the user's other devices. */
export async function listForwardHistory(): Promise<Forward[]> {
  const { data } = await http.get<Forward[]>('/api/v1/forwards/history', { headers: deviceHeaders() })
  return Array.isArray(data) ? data : []
}

/** Account-wide resumable uploads, used as the authoritative upload ledger. */
export async function listUploadTasks(): Promise<UploadTask[]> {
  const { data } = await http.get<UploadTask[]>('/api/v1/transfers/tasks')
  return Array.isArray(data) ? data : []
}

export async function getForward(forwardId: string): Promise<Forward> {
  const { data } = await http.get<Forward>(
    `/api/v1/forwards/${encodeURIComponent(forwardId)}`, { headers: deviceHeaders() },
  )
  return data
}

export async function createRelayForward(args: {
  sourceDeviceId: string
  targetDeviceId: string
  destinationPath: string
  relayUploadId: string
  files: ForwardFile[]
}): Promise<Forward> {
  const { data } = await http.post<Forward>(
    '/api/v1/forwards',
    {
      sourceDeviceId: args.sourceDeviceId,
      targetDeviceId: args.targetDeviceId,
      destinationPath: args.destinationPath,
      deleteSource: false,
      channel: 'RELAY',
      relayUploadId: args.relayUploadId,
      files: args.files,
    },
    { headers: deviceHeaders() },
  )
  return data
}

export async function cancelForward(forwardId: string): Promise<Forward> {
  const { data } = await http.delete<Forward>(
    `/api/v1/forwards/${encodeURIComponent(forwardId)}`, { headers: deviceHeaders() },
  )
  return data
}
