import cotocoa

app = cotocoa.App("thermostat")


class Thermostat:
    def __init__(self, low, high):
        self.low, self.high, self.on = low, high, False

    @app.on("mean")
    def see(self, frame):
        was, mean = self.on, frame.array[0]
        self.on = mean < (self.high if self.on else self.low)
        if self.on != was:
            print(f"step {frame.step}: mean {mean:.2f}, heater {'on' if self.on else 'off'}", flush=True)

    @app.provide("heater")
    def power(self, now):
        return 1.0 if self.on else 0.0


app.register(Thermostat, 15, 18)
app.run()
