wrk.method = "POST"
wrk.body = '{"delta":1}'
wrk.headers["Content-Type"] = "application/json"

done = function(summary, latency, requests)
    print(string.format("p99.9: %.3f ms",
        latency:percentile(99.9) / 1000))
end
