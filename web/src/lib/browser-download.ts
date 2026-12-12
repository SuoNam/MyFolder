import { BASE_URL } from '@/api'

let sequence = 0

/** Give each transfer a separate navigation target. Reusing or removing a frame
 * on a timer can cancel an earlier request while it is still preparing a ZIP.
 * An attachment does not navigate the frame or fire a completion event. */
export function startBrowserDownload(ticket: string, onError: () => void) {
  const frame = document.createElement('iframe')
  frame.hidden = true
  frame.name = `myfolder-download-${++sequence}`
  frame.title = '文件下载'
  document.body.appendChild(frame)
  frame.onload = () => {
    if (frame.contentDocument?.URL === 'about:blank') return
    // With Content-Disposition: attachment the browser takes over. A document
    // loaded instead (including a cross-origin error page) means no download.
    frame.remove()
    onError()
  }

  const form = document.createElement('form')
  form.hidden = true
  form.method = 'post'
  form.action = `${BASE_URL}/file/download-content`
  form.target = frame.name
  const field = document.createElement('input')
  field.type = 'hidden'
  field.name = 'ticket'
  field.value = ticket
  form.appendChild(field)
  document.body.appendChild(form)
  try {
    form.submit()
  } catch (error) {
    frame.remove()
    throw error
  } finally {
    form.remove()
  }
}
