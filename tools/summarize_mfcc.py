"""Aggregate machine-readable ESP32 comparisons; performs no inference."""
import argparse
import json
from pathlib import Path
import statistics

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument('--log', default='model_analysis/mfcc/serial.log')
parser.add_argument('--output', default='model_analysis/mfcc/results.json')
args = parser.parse_args()
text = (root / args.log).read_text(encoding='utf-8')
rows = [json.loads(line.removeprefix('RESULT ')) for line in text.splitlines() if line.startswith('RESULT ')]
reference = json.loads((root / 'model_analysis/mfcc/reference_manifest.json').read_text())
expected = {r['name'] for r in reference['fixtures']}
complete = len(rows) == len(expected)*3 and all(
    {r['pass'] for r in rows if r['fixture']==name} == {1,2,3} for name in expected)
summary = {'complete': complete, 'pass': complete and all(r['ok'] for r in rows) and 'SUITE PASS:' in text,
           'comparisons': len(rows), 'fixtures': []}
summary['exact_tensor_parity'] = complete and all(r['finite'] and r['quant_diff_count']==0 and r['quant_max_diff']==0 for r in rows)
summary['exact_score_parity'] = complete and all(r['reference_scores']==r['esp_scores'] and r['reference_class']==r['esp_class'] for r in rows)
summary['strict_float_pass'] = complete and all(r['max_abs']<=0.005 and r['rmse']<=0.001 for r in rows)
for name in sorted(expected):
    group = [r for r in rows if r['fixture']==name]
    if not group:
        continue
    record = {'name': name, 'pass': all(r['ok'] for r in group),
              'max_abs': max(r['max_abs'] for r in group),
              'rmse': max(r['rmse'] for r in group),
              'quant_diff_count': max(r['quant_diff_count'] for r in group),
              'quant_max_diff': max(r['quant_max_diff'] for r in group),
              'wraps': group[0]['wraps'], 'out_of_range': group[0]['out_of_range'],
              'reference_class': group[0]['reference_class'], 'esp_class': group[0]['esp_class'],
              'score_max_abs': max(r['score_max_abs'] for r in group),
              'preprocess_us_mean': statistics.mean(r['preprocess_us'] for r in group),
              'total_us_mean': statistics.mean(r['total_us'] for r in group)}
    summary['fixtures'].append(record)
    print(f"{name:14s} {'PASS' if record['pass'] else 'FAIL'} max={record['max_abs']:.6g} rmse={record['rmse']:.6g} q={record['quant_diff_count']}/490 maxQ={record['quant_max_diff']} scores={record['score_max_abs']:.6g} class={record['reference_class']}/{record['esp_class']} prep={record['preprocess_us_mean']/1000:.3f}ms total={record['total_us_mean']/1000:.3f}ms")
if rows:
    for key in ('preprocess_us','esp_invoke_us','total_us'):
        summary[key] = {'min': min(r[key] for r in rows), 'mean': statistics.mean(r[key] for r in rows),
                        'max': max(r[key] for r in rows)}
summary['rows'] = rows
(root / args.output).write_text(json.dumps(summary, indent=2)+'\n')
print('COMPLETE:',complete,'OVERALL:',summary['pass'])
print('STRICT FLOAT:',summary['strict_float_pass'],'EXACT INPUT TENSORS:',summary['exact_tensor_parity'],
      'EXACT SCORES:',summary['exact_score_parity'])
raise SystemExit(0 if summary['pass'] else 1)
