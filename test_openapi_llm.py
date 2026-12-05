import requests, json

url = 'http://test2.chire.com:8001/v1/chat/completions'

# 1. 先测小请求确认服务正常
r = requests.post(url, json={
    'model':'qwen2.5-7b',
    'messages':[{'role':'user','content':'hi'}],
    'max_tokens':16
}, timeout=120)
print('Basic test:', r.status_code, r.json().get('choices', [{}])[0].get('message', {}).get('content', '')[:100])

# 2. 测 65536 字节输入（约 16K 英文 token，在 32K 窗口内）
big_text = 'Hello world. ' * 5000  # ~65000 bytes
print('Input size: %d bytes' % len(big_text))
r = requests.post(url, json={
    'model':'qwen2.5-7b',
    'messages':[{'role':'user','content': big_text + ' What did I say?'}],
    'max_tokens':128
}, timeout=120)
print('65536-byte test:', r.status_code)
if r.status_code == 200:
    print('Response:', r.json().get('choices', [{}])[0].get('message', {}).get('content', '')[:200])
else:
    print('Error:', r.text[:500])

# 3. 测 max_tokens=65536（预期超限报错）
r = requests.post(url, json={
    'model':'qwen2.5-7b',
    'messages':[{'role':'user','content':'hello'}],
    'max_tokens':65536
}, timeout=120)
print('max_tokens=65536 test:', r.status_code, r.text[:300])
