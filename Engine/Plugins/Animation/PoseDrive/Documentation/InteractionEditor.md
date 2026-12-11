# Interaction editor

Open the Interaction asset in the Asset Table. Use **Details → Clips** to choose an animation library and assign a clip to each role.

## Test placement without changing the interaction

Select **Test positions** above the viewport. In **Details → Test**, move the leader or change the partner's distance, bearing or facing. The result at the top answers whether the interaction matches these starting positions; **Why?** explains the result without requiring a hover. Invalid input is not a match result. **Matched placement** previews authored anchors and contact correction instead.

**Save** writes authored edits to the interaction and preview test values to project data. An unsaved test change still counts as a change when closing the editor. Saving the test does **not** move the roles' authored anchors. To edit anchors or create named contacts, open **Roles** and select the appropriate cell.

## Author rules

- **Rules → Conditions:** choose **Add condition**. A condition reads a named value and applies optional lower and upper bounds. All configured conditions must pass.
- **Rules → Contact links:** use **Add link** to join existing named contacts on two roles. **Correction** edits the portion of the clip used for contact adjustment.
- Select a row to edit or remove that condition or link. The header action remains available even when there are no rows.
- Choose **Viewport** to close the dock, or hide **Details** to give the preview more room. Drag to orbit; pinch or scroll to zoom.
