from pathlib import Path

f = Path('/home/thebrokenmirror/lineage18.1/frameworks/base/packages/SystemUI/src/com/android/systemui/BatteryMeterView.java')
s = f.read_text()

a_old = """                mBatteryController.getEstimatedTimeRemainingString((String estimate) -> {
                    if (estimate != null) {
"""
a_new = """                mBatteryController.getEstimatedTimeRemainingString((String estimate) -> {
                    // hws10101u: this callback is asynchronous.  updateShowPercent()
                    // can remove and null mBatteryPercentView while the request is
                    // still in flight (battery-unknown transition at boot, battery
                    // style or percent-mode change), and the null dereference used
                    // to kill SystemUI's main thread.
                    if (mBatteryPercentView == null) {
                        return;
                    }
                    if (estimate != null) {
"""
assert s.count(a_old) == 1, 'estimate lambda block not found'
s = s.replace(a_old, a_new, 1)

b_old = """    private void setPercentTextAtCurrentLevel() {
        mBatteryPercentView.setText(
"""
b_new = """    private void setPercentTextAtCurrentLevel() {
        // hws10101u: same asynchronous race - the percent view may already be gone.
        if (mBatteryPercentView == null) {
            return;
        }
        mBatteryPercentView.setText(
"""
assert s.count(b_old) == 1, 'setPercentTextAtCurrentLevel block not found'
s = s.replace(b_old, b_new, 1)

f.write_text(s)
print('patched', f)
