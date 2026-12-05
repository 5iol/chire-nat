import urllib.request
import time
from concurrent.futures import ThreadPoolExecutor, as_completed

def make_request(i):
    try:
        start = time.time()
        response = urllib.request.urlopen('http://localhost:8888/', timeout=120)
        data = response.read()
        elapsed = time.time() - start
        return {'request': i+1, 'status': response.status, 'size': len(data), 'time_ms': elapsed * 1000}
    except Exception as e:
        return {'request': i+1, 'status': 'FAILED', 'error': str(e)}

print('Starting 20 concurrent requests (simulating JS bundles)...')
start_time = time.time()
results = []

with ThreadPoolExecutor(max_workers=20) as executor:
    futures = [executor.submit(make_request, i) for i in range(20)]
    for future in as_completed(futures):
        result = future.result()
        results.append(result)
        if result['status'] == 200:
            print(f"Request {result['request']}: Status={result['status']}, Size={result['size']}B, Time={result['time_ms']:.0f}ms")
        else:
            print(f"Request {result['request']}: FAILED - {result.get('error', 'Unknown error')}")

total_time = time.time() - start_time
success_count = sum(1 for r in results if r['status'] == 200)
avg_time = sum(r['time_ms'] for r in results if r['status'] == 200) / max(success_count, 1)

print(f'\nTotal time: {total_time:.3f}s')
print(f'Success rate: {success_count}/20')
if success_count > 0:
    print(f'Average time: {avg_time:.0f}ms')
