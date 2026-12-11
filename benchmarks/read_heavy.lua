local counter = 0

request = function()
    counter = counter + 1

    if counter % 10 == 0 then
        return wrk.format(
            "PATCH",
            "/items/1",
            {["Content-Type"] = "application/json"},
            '{"value":100}'
        )
    end

    return wrk.format("GET", "/items/1")
end

done = function(summary, latency, requests)
    print(string.format("p99.9: %.3f ms",
        latency:percentile(99.9) / 1000))
end
